#!/usr/bin/env python3
"""
PC test for the F28 network install: runs the REAL stock F28 bootloader
(from a dump of the stock flash) and the Kojot installer in unicorn, with
the stock application's side (TFTP download into SPI flash, `backup`
command) done in Python the way the reverse-engineered stock code does it.

    venv/bin/python test/f28stockemu.py f28-stock.bin build/f28/kojot-f28-<ver>.img

Cases:
  backup     stock `backup`: bootloader takes the request, both banks valid
  install    SNMP upgrade with the Kojot image -> installer -> Kojot boots
             from slot B with the unit's MAC, flash layout as expected
  cut        power cut while the installer erases the old firmware (after
             the bootloader rewrite): Kojot still starts from slot B
  badimage   image with a broken firmware CRC: installer changes nothing,
             after 5 failed starts the stock bootloader restores the
             stock firmware from the backup bank
  nobackup   factory unit: the stock app refuses the upgrade (status 20)
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import f28emu  # noqa: E402
from unicorn import Uc, UcError, UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_HOOK_INTR, UC_HOOK_MEM_WRITE, UC_HOOK_CODE  # noqa: E402
from unicorn.m68k_const import UC_CPU_M68K_CFV4E, UC_M68K_REG_PC, UC_M68K_REG_A7, UC_M68K_REG_SR  # noqa: E402

FLASH, RAM, PERIPH = 0x20000, 0x800000, 0xFFFF8000
SPI_SIZE = 0x80000
REQ_ADDR = 0x7FFD3
MAGIC_ADDR, MAGIC = 0x800000, 0xBEEF5A5A
MONITOR = 0x77C
STOCK_VERSION = b"2.1.2-0.1"
CFG = 0x1400


def crc8(data, crc=0):
    for b in data:
        for _ in range(8):
            crc = (crc >> 1) ^ 0x8C if (crc ^ b) & 1 else crc >> 1
            b >>= 1
    return crc


class Board(f28emu.Board):
    """f28emu's peripheral models + SPI2 with a 512 KB SPI flash on PTE2 CS."""

    def __init__(self, flash, spi, srs):
        super().__init__(flash, [])
        self.flash = flash                    # share: the caller sees flash changes
        self.spi = spi
        self.r["srs"] = srs
        self.cs = False
        self.cmd = []
        self.miso = 0xFF
        self.pte = 0xFF
        self.wel = False
        self.stop_text = None

    def rd(self, uc, off, size, x):
        a = PERIPH + off
        if a == 0xFFFF81E3:
            return 0xA0                       # SPRF | SPTEF
        if a == 0xFFFF81E5:
            return self.miso
        if a == 0xFFFF8040:
            return self.pte
        return super().rd(uc, off, size, x)

    def wr(self, uc, off, size, value, x):
        a = PERIPH + off
        if a == 0xFFFF8040:
            was = self.cs
            self.pte = value & 0xFF
            self.cs = not (value & 4)
            if was and not self.cs:
                self.spi_end()
            if self.cs and not was:
                self.cmd = []
            return
        if a == 0xFFFF81E5:
            self.miso = self.spi_byte(value & 0xFF)
            return
        if a == 0xFFFF8100:
            return                            # COP kick / SRS write
        super().wr(uc, off, size, value, x)
        if a == 0xFFFF8167 and self.stop_text and self.stop_text in self.out:
            uc.emu_stop()

    def spi_byte(self, b):
        c = self.cmd
        c.append(b)
        op = c[0]
        if op == 0x03 and len(c) > 4:
            addr = ((c[1] << 16) | (c[2] << 8) | c[3]) + len(c) - 5
            return self.spi[addr % SPI_SIZE]
        if op == 0x05:
            return 0x00
        return 0xFF

    def spi_end(self):
        c = self.cmd
        if not c:
            return
        if c[0] == 0x06:
            self.wel = True
        elif c[0] == 0x02 and self.wel and len(c) > 4:
            addr = (c[1] << 16) | (c[2] << 8) | c[3]
            for i, b in enumerate(c[4:]):
                self.spi[(addr & ~0xFF) | ((addr + i) & 0xFF)] &= b
        elif c[0] in (0x20, 0xD8) and self.wel:
            addr = (c[1] << 16) | (c[2] << 8) | c[3]
            n = 0x1000 if c[0] == 0x20 else 0x10000
            addr &= ~(n - 1)
            self.spi[addr:addr + n] = b"\xff" * n
        self.cmd = []

    def flash_write(self, uc, access, addr, size, value, _):
        if addr < FLASH:
            self.latch = (addr & ~3, value)

    def flash_launch(self, uc):
        cmd = self.r.get(0xFFFF82E6)
        if cmd == 0x25:                       # burst program = program
            self.r[0xFFFF82E6] = 0x20
        super().flash_launch(uc)


INST_SKIPS = []      # RAM addresses of the installer's MOVEC to CPUCR


def installer_skips(instbin):
    """The installer runs from RAM at 0x800800 (its body follows the stub in
    flash at __flash_end = 0x1850): QEMU knows no CPUCR, skip those MOVECs."""
    flash_end = 0x50
    out, i = [], instbin.find(b"\x4e\x7b\x08\x02")
    while i >= 0:
        if i % 2 == 0 and i >= flash_end:
            out.append(0x800800 + i - flash_end)
        i = instbin.find(b"\x4e\x7b\x08\x02", i + 1)
    return out


def run(board, ram, pc=None, stop_at=(), max_insn=400_000_000):
    """One start of the chip from reset. Returns (why, pc, ram)."""
    uc = Uc(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_CPU_M68K_CFV4E)
    uc.mem_map(0, FLASH)
    uc.mem_write(0, bytes(board.flash))
    for a in f28emu.movec_cpucr(board.flash) + INST_SKIPS:
        uc.hook_add(UC_HOOK_CODE, f28emu.skip4, begin=a, end=a)
    uc.mem_map(RAM, 0x8000)
    uc.mem_write(RAM, bytes(ram))
    uc.mmio_map(PERIPH, 0x8000, board.rd, None, board.wr, None)
    uc.hook_add(UC_HOOK_MEM_WRITE, board.flash_write, begin=0, end=FLASH - 1)
    state = {"why": None}

    def on_intr(uc, intno, _):
        state["why"] = f"exception {intno}"
        uc.emu_stop()

    def on_stop(uc, addr, size, _):
        state["why"] = f"reached {addr:#x}"
        uc.emu_stop()

    uc.hook_add(UC_HOOK_INTR, on_intr)
    for a in stop_at:
        uc.hook_add(UC_HOOK_CODE, on_stop, begin=a, end=a)
    sp, pc0 = struct.unpack(">II", board.flash[0:8])
    uc.reg_write(UC_M68K_REG_A7, sp)
    uc.reg_write(UC_M68K_REG_SR, 0x2700)
    try:
        uc.emu_start(pc if pc is not None else pc0, 0xFFFFFFFF, count=max_insn)
    except UcError as e:
        state["why"] = f"{e}"
    endpc = uc.reg_read(UC_M68K_REG_PC)
    if state["why"] is None:
        state["why"] = "stop text" if board.stop_text and board.stop_text in board.out else "limit"
    return state["why"], endpc, bytearray(uc.mem_read(RAM, 0x6000))


# ------------------------------------------------- stock application side
def request(kind, bank):
    """13-byte bootloader request, as stock 0x2518 builds it."""
    if kind == "backup":
        r = struct.pack(">BII", 3, 0, 0x20000)
        flag = 1
    else:
        r = struct.pack(">BII", bank + 1, 0 if bank == 0 else 0x20000, 0)
        flag = 2
    r += bytes([2, flag])
    return r + struct.pack(">H", crc8(r))


def spi_put_request(spi, req):
    spi[REQ_ADDR:REQ_ADDR + len(req)] = req


def app_backup(flash, spi):
    """`system backup` (stock 0x5cf0): image 0x1800 + 0x1E800 to both banks."""
    img = bytes(flash[0x1800:0x20000])
    hdr = bytearray(struct.pack(">HHIIHHB", 0, crc8(img), len(img), 0x1800, 4, 1, 1)
                    + STOCK_VERSION.ljust(15, b"\0"))
    hdr[0:2] = struct.pack(">H", crc8(hdr))
    for base in (0, 0x20000):
        spi[base:base + 0x20000] = b"\xff" * 0x20000
        spi[base:base + 32] = hdr
        spi[base + 32:base + 32 + len(img)] = img
    spi_put_request(spi, request("backup", 0))


def app_bank(flash):
    """stock 0x5e08: bank for a new image, or None = 'no backup' (status 20)."""
    d0 = flash[CFG + 0x20]
    cand = 1 if not d0 & 1 else 0
    if flash[CFG + 0x20 + 32 * cand] & 2:
        return None
    return (~cand) & 1


def app_upgrade(flash, spi, imgfile):
    """stock 0x5860: TFTP image -> SPI bank + request. Returns status."""
    bank = app_bank(flash)
    if bank is None:
        return 20
    hdr = bytearray(imgfile[:32])
    stored = struct.unpack(">H", hdr[0:2])[0]
    hdr0 = bytearray(hdr)
    hdr0[0:2] = b"\0\0"
    dcrc, length, _addr, hw = struct.unpack(">HIIH", hdr[2:14])
    if crc8(hdr0) != stored or hw != 4 or hdr[16] != 1 or hdr[17:17 + len(STOCK_VERSION)] == STOCK_VERSION:
        return 18
    plain = bytes(b ^ (dcrc & 0xFF) for b in imgfile[32:32 + length])
    if crc8(plain) != dcrc & 0xFF:
        return 18
    base = 0x20000 * bank
    spi[base:base + 0x20000] = b"\xff" * 0x20000
    spi[base:base + 32] = hdr
    spi[base + 32:base + 32 + length] = plain
    spi_put_request(spi, request("upgrade", bank))
    return 0


# ---------------------------------------------------------------- the test
class Test:
    def __init__(self):
        self.ok = True

    def check(self, cond, msg):
        print(("ok   " if cond else "FAIL ") + msg)
        self.ok &= bool(cond)


def boot_after_app_reset(flash, spi, ram, stop_at, srs=0x20, stop_text=None):
    """The stock app wrote the magic and let the COP reset the chip."""
    struct.pack_into(">I", ram, 0, MAGIC)
    b = Board(flash, spi, srs)
    b.stop_text = stop_text
    why, pc, ram = run(b, ram, stop_at=stop_at)
    return b, why, pc, ram


def kojot_start(flash, srs):
    b = f28emu.Board(flash, ["info", "reboot"])
    b.r["srs"] = srs
    why = f28emu.run(b, max_insn=300_000_000)
    return b, why, b.out.decode("latin1").replace("\r", "")


def install(t, stock, img, cut=False, bad=False):
    flash = bytearray(stock)
    spi = bytearray(b"\xff" * SPI_SIZE)
    ram = bytearray(0x6000)
    stock_entry = struct.unpack_from(">I", stock, 0x1804)[0]

    # 1. `backup` once (serial console), stock bootloader takes the request
    app_backup(flash, spi)
    b, why, pc, ram = boot_after_app_reset(flash, spi, ram, (stock_entry, MONITOR))
    t.check(why == f"reached {stock_entry:#x}", f"backup: stock bootloader restarts the stock app ({why})")
    d0, d1 = flash[CFG + 0x20], flash[CFG + 0x40]
    t.check(not d0 & 2 and not d1 & 2, f"backup: both banks marked valid (flags {d0:#04x} {d1:#04x})")

    # 2. SNMP upgrade with the Kojot image
    if bad:
        img = bytearray(img)
        # flip one byte of the slot B firmware inside the scrambled payload,
        # then fix the record's CRC-8 so the stock checks still pass
        dcrc = struct.unpack(">H", img[2:4])[0] & 0xFF
        plain = bytearray(b ^ dcrc for b in img[32:])
        plain[0x10000 - 0x1800 + 0x200] ^= 0x01
        ncrc = crc8(plain)
        hdr = bytearray(img[:32])
        hdr[2:4] = struct.pack(">H", ncrc)
        hdr[0:2] = b"\0\0"
        hdr[0:2] = struct.pack(">H", crc8(hdr))
        img = bytes(hdr) + bytes(b ^ ncrc for b in plain)
    st = app_upgrade(flash, spi, img)
    t.check(st == 0, f"upgrade: stock app accepts the image (status {st})")
    if st:
        return
    stop_text = b"Erasing old firmware" if cut else (b"Nothing was changed" if bad else None)
    b, why, pc, ram = boot_after_app_reset(flash, spi, ram, (stock_entry, MONITOR), stop_text=stop_text)
    text = b.out.decode("latin1").replace("\r", "")
    print("   installer output:", " | ".join(x for x in text.split("\n") if x.strip())[-400:])
    t.check("Kojot installer (F28)" in text, "installer started by the stock bootloader")

    if bad:
        t.check("Firmware CRC mismatch" in text and "Nothing was changed" in text, "bad image detected, nothing written")
        t.check(flash[0:0x1400] == stock[0:0x1400] and flash[0x1800:0x1C00] != stock[0x1800:0x1C00],
                "stock bootloader untouched (its config sector 0x1400 counts the failed starts)")
        # the installer stops kicking the COP: watchdog resets
        for n in range(1, 8):
            b = Board(flash, spi, 0x20)
            b.stop_text = b"Nothing was changed"
            why, pc, ram = run(b, ram, stop_at=(stock_entry, MONITOR))
            if why == f"reached {stock_entry:#x}":
                break
        t.check(why == f"reached {stock_entry:#x}", f"after {n} COP resets the stock bootloader starts the stock app")
        t.check(flash[0x1800:] == stock[0x1800:], "stock firmware restored from the backup bank")
        return

    if cut:
        t.check(why == "stop text", "power cut while erasing the old firmware")
    else:
        t.check(why == "exception 8", f"installer ends in a privilege violation = ILOP reset ({why})")
        t.check("Done, starting Kojot" in text, "installer finished")
        t.check("MAC 00:D0:50:42:14:C5" in text, "installer found the unit's MAC")

    # 3. flash layout after the installer
    boot = open(os.path.join(os.path.dirname(sys.argv[2]), "kojot-f28-boot.bin"), "rb").read()
    t.check(flash[0:0x3E0] == boot[0:0x3E0] and flash[0x400:len(boot)] == boot[0x400:], "Kojot bootloader at 0x0000")
    t.check(flash[0x3E0:0x400] == stock[0x3E0:0x400], "unit data 0x3E0-0x3FF kept (MAC, trims)")
    if not cut:
        t.check(flash[0x1000:0x10000] == b"\xff" * 0xF000, "0x1000-0xFFFF erased (old stock, installer, slot A)")
        t.check(flash[0x1F000:] == b"\xff" * 0x1000, "config sectors erased")

    # 4. next start: the Kojot bootloader (POR after a cut, ILOP after the installer)
    b, why, text = kojot_start(flash, 0x82 if cut else 0x10)
    t.check("Kojot switch firmware" in text and "for F28" in text, "Kojot firmware starts")
    t.check("firmware: slot B" in text and "slot A empty" in text, "it runs from slot B, slot A empty")
    t.check("00:d0:50:42:14:c5" in text, "Kojot uses the unit's MAC")
    if "firmware: slot B" not in text:
        print(text[:2500])


def main():
    stock = open(sys.argv[1], "rb").read()
    img = open(sys.argv[2], "rb").read()
    inst = open(os.path.join(os.path.dirname(sys.argv[2]), "kojot-f28-inst.bin"), "rb").read()
    assert inst[0x50:0x52] != b"\xff\xff" and struct.unpack(">I", inst[4:8])[0] == 0x1808
    INST_SKIPS.extend(installer_skips(inst))
    which = sys.argv[3:] or ["nobackup", "install", "cut", "badimage"]
    t = Test()
    for case in which:
        print(f"== {case}")
        if case == "nobackup":
            st = app_upgrade(bytearray(stock), bytearray(b"\xff" * SPI_SIZE), img)
            t.check(st == 20, f"factory unit refuses the upgrade with status 20 (got {st})")
        elif case == "install":
            install(t, stock, img)
        elif case == "cut":
            install(t, stock, img, cut=True)
        elif case == "badimage":
            install(t, stock, img, bad=True)
    print("ALL OK" if t.ok else "SOME CHECKS FAILED")
    sys.exit(0 if t.ok else 1)


if __name__ == "__main__":
    main()
