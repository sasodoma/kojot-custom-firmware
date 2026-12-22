#!/usr/bin/env python3
"""
PC test for the network install path (tools/mkstockimg.py + inst/inst.c).

Runs the REAL stock bootloader from a stock flash dump in an emulated
ColdFire (unicorn, CFV4E core) with simple models of the QSPI + SPI flash,
the CFM flash controller, UART0, clocks and the reset controller:

  1. the stock app's part is done in Python: parse the upgrade file the way
     the app does (header CRC, HW id, type, version, de-scramble, data CRC)
     and store header + payload at SPI flash 0, set the reboot mailbox
  2. soft reset -> stock bootloader copies the payload into internal flash
     and jumps to 0x2000 -> our installer runs and soft resets
  3. the final internal flash must equal kojot-flash.bin with this unit's
     data (0x418-0x43F) from the dump, and 0xFF everywhere else

Extra cases: power cut in the middle of the installer (it must start again
and finish), and a damaged image (installer must ask the stock bootloader to
reload from SPI, then give up after 3 tries).

    python -m venv venv && venv/bin/pip install unicorn
    venv/bin/python test/stockemu.py stock.bin build/f29/kojot-f29-flash.bin build/f29/kojot-f29-<ver>.img
"""
import struct
import sys

from unicorn import (Uc, UcError, UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_HOOK_INTR)
from unicorn.m68k_const import UC_CPU_M68K_CFV4E, UC_M68K_REG_PC, UC_M68K_REG_A7, UC_M68K_REG_SR

FLASH_SIZE = 0x80000
SRAM = 0x20000000
IPS = 0x40000000
BACKDOOR = 0x44000000


def crc8(data, crc=0):
    for b in data:
        for _ in range(8):
            crc = (crc >> 1) ^ 0x8C if (crc ^ b) & 1 else crc >> 1
            b >>= 1
    return crc


def stock_app_receive(img, running_version=b"2.2.1b1-0.1"):
    """What the stock app does with a TFTP upgrade file (0xd292/0xcda2/0xccdc).
    Returns the SPI flash content it writes (header + plain payload)."""
    spi = bytearray()
    pos, found1 = 0, False
    while pos + 32 <= len(img):
        hdr = bytearray(img[pos:pos + 32])
        want = struct.unpack(">H", hdr[0:2])[0]
        hdr[0:2] = b"\0\0"
        assert want == crc8(hdr), "CRC on header failed"
        hdr[0:2] = img[pos:pos + 2]
        dcrc, length, addr, hw, hwvar, typ = struct.unpack(">HIIHHB", hdr[2:17])
        ver = bytes(hdr[17:32]).split(b"\0")[0]
        print(f"  app: header type {typ} len 0x{length:x} addr 0x{addr:x} hw {hw} ver {ver!r}")
        body = img[pos + 32:pos + 32 + length]
        assert len(body) == length, "short file"
        accept = hw == 5 and typ in (1, 3, 4) and ver != running_version[:15]
        assert accept, "app would skip this record"
        plain = bytes(b ^ (dcrc & 0xFF) for b in body)
        assert crc8(plain) == dcrc, "Image CRC failed"
        spi += hdr + plain
        assert len(spi) < 0x140000
        found1 |= typ == 1
        pos += 32 + length
    assert pos == len(img), "trailing bytes"
    assert found1, "no type 1 record"
    return spi


class Board:
    def __init__(self, flash, spi):
        self.flash = bytearray(flash)
        self.spi = bytearray(spi) + b"\xff" * (0x200000 - len(spi))
        self.regs = {}
        self.uart = bytearray()
        self.cs_low = False
        self.spi_cmd = []
        self.qar = 0
        self.qram = [0] * 0x30
        self.cfm_addr = None
        self.cfm_data = 0
        self.cfm_cmd = 0
        self.reset_req = False
        self.rsr = 0x08                 # POR
        self.cfm_ops = 0                # erase/program count, for power cuts
        self.cut_after = None
        self.power_cut = False
        self.erases = []                # (op number, page) of every erase

    # ---- SPI flash (only READ 0x03 and JEDEC ID 0x9F are used) ----
    def spi_xfer(self, tx):
        self.spi_cmd.append(tx)
        c = self.spi_cmd
        if c[0] == 0x9F:
            return [0xFF, 0x20, 0x20, 0x15][min(len(c) - 1, 3)]
        if c[0] == 0x03 and len(c) > 4:
            a = (c[1] << 16) | (c[2] << 8) | c[3]
            return self.spi[a + len(c) - 5]
        return 0xFF

    # ---- MMIO ----
    def rd(self, uc, off, size, _):
        a = IPS + off
        if a == 0x40120002:             # SYNSR: PLL locked
            v = 0x08
        elif a == 0x40110001:
            v = self.rsr
        elif a == 0x40000204:           # UART0 USR: TX ready + empty
            v = 0x0C
        elif a == 0x401D0020:           # CFMUSTAT: idle
            v = 0xC0
        elif a == 0x401D0002:           # CFMCLKD: DIVLD once written
            v = self.regs.get(a, 0) | (0x80 if a in self.regs else 0)
        elif a == 0x40000344:           # QDLYR: transfer done
            v = 0
        elif a == 0x4000034C:           # QIR: SPIF
            v = 1
        elif a == 0x40000354:           # QDR
            v = self.qram[self.qar & 0x3F] if self.qar < 0x30 else 0
            self.qar += 1
        else:
            v = 0
            for i in range(size):
                v = (v << 8) | self.regs.get(a + i, 0)
            return v
        return v

    def wr(self, uc, off, size, value, _):
        a = IPS + off
        for i in range(size):
            self.regs[a + i] = (value >> (8 * (size - 1 - i))) & 0xFF
        if a == 0x4000020C:
            self.uart.append(value & 0xFF)
        elif a == 0x40110000 and value & 0x80:
            self.reset_req = True
            uc.emu_stop()
        elif a == 0x40000350:
            self.qar = value
        elif a == 0x40000354:
            if self.qar < 0x30:
                self.qram[self.qar] = value & 0xFFFF
            self.qar += 1
        elif a == 0x40000344 and value & 0x8000:      # QDLYR SPE: run queue
            qwr = (self.regs.get(0x40000348, 0) << 8) | self.regs.get(0x40000349, 0)
            end = (qwr >> 8) & 0xF
            for i in range(end + 1):
                self.qram[0x10 + i] = self.spi_xfer(self.qram[i] & 0xFF)
        elif a == 0x40100054 and size == 1 and not value & 0x08:   # CLRQS: CS low
            if not self.cs_low:
                self.cs_low, self.spi_cmd = True, []
        elif a == 0x4010003C:           # SETQS / PORTQS write: CS high
            if value & 0x08:
                self.cs_low, self.spi_cmd = False, []
        elif a == 0x401D0024:
            self.cfm_cmd = value & 0xFF
        elif a == 0x401D0020 and value & 0x80:        # CBEIF: launch
            self.cfm_launch(uc)

    def bd_wr(self, uc, off, size, value, _):
        assert size == 4 and off % 4 == 0, f"backdoor write {off:x}/{size}"
        self.cfm_addr, self.cfm_data = off, value

    def bd_rd(self, uc, off, size, _):
        return int.from_bytes(self.flash[off:off + size], "big")

    def cfm_launch(self, uc):
        if self.power_cut:
            return
        a = self.cfm_addr
        if self.cfm_cmd == 0x40:
            p = a & ~0xFFF
            self.erases.append((self.cfm_ops, p))
            self.flash[p:p + 0x1000] = b"\xff" * 0x1000
        elif self.cfm_cmd == 0x20:
            old = int.from_bytes(self.flash[a:a + 4], "big")
            self.flash[a:a + 4] = (old & self.cfm_data).to_bytes(4, "big")
        else:
            raise AssertionError(f"CFM cmd {self.cfm_cmd:#x}")
        p = a & ~0xFFF
        uc.mem_write(p, emu_view(self.flash, p, p + 0x1000))
        self.cfm_ops += 1
        if self.cut_after is not None and self.cfm_ops >= self.cut_after:
            self.power_cut = True
            uc.emu_stop()


def run(board, sram=None, max_insn=400_000_000):
    """Reset the CPU and run until it requests a reset, halts or loses power."""
    uc = Uc(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_CPU_M68K_CFV4E)
    uc.mem_map(0, FLASH_SIZE)
    uc.mem_write(0, emu_view(board.flash))
    uc.mem_map(SRAM, 0x10000)
    uc.mem_map(0x10000000, 0x100000)            # FlexBus SRAM (unused)
    if sram is not None:
        uc.mem_write(SRAM, bytes(sram))
    uc.mmio_map(IPS, 0x200000, board.rd, None, board.wr, None)
    uc.mmio_map(BACKDOOR, FLASH_SIZE, board.bd_rd, None, board.bd_wr, None)
    state = {"stop": None}

    def on_intr(uc, intno, _):
        pc = uc.reg_read(UC_M68K_REG_PC)
        op = int.from_bytes(uc.mem_read(pc, 2), "big") if pc < FLASH_SIZE or SRAM <= pc < SRAM + 0x10000 else 0
        state["stop"] = f"exception {intno} at {pc:#x} op {op:#06x}"
        uc.emu_stop()

    uc.hook_add(UC_HOOK_INTR, on_intr)
    sp, pc = struct.unpack(">II", board.flash[0:8])
    uc.reg_write(UC_M68K_REG_A7, sp)
    uc.reg_write(UC_M68K_REG_SR, 0x2700)
    board.reset_req = False
    try:
        uc.emu_start(pc, 0xFFFFFFFF, count=max_insn)
    except UcError as e:
        state["stop"] = f"{e} at {uc.reg_read(UC_M68K_REG_PC):#x}"
    if board.reset_req:
        state["stop"] = "soft reset"
    elif board.power_cut:
        state["stop"] = "power cut"
    return state["stop"] or "instruction limit", bytes(uc.mem_read(SRAM, 0x10000))


def emu_view(flash, start=0, end=FLASH_SIZE):
    """QEMU aborts on MOVEC to RAMBAR/FLASHBAR (0x0C04/0x0C05), which the
    emulation does not need: show them to the CPU as two NOPs. Only in the
    code of the stock bootloader (0x0-0x1FFF) and the installer stub at
    0x2000, so that data (the Kojot image) stays as it is."""
    b = bytearray(flash[start:end])
    i = b.find(b"\x4e\x7b\x0c")
    while i >= 0:
        if i % 2 == 0 and b[i + 3] in (4, 5) and (start + i in (0xA28, 0xB18) or
                                                         0x2000 <= start + i < 0x2040):
            b[i:i + 4] = b"\x4e\x71\x4e\x71"
        i = b.find(b"\x4e\x7b\x0c", i + 1)
    return bytes(b)


def mailbox_upgrade(sram):
    s = bytearray(sram)
    s[0xFFF7:0xFFFB] = struct.pack(">I", 1)
    s[0xFFFB:0xFFFF] = struct.pack(">I", 0x34DA)
    s[0xFFFF] = 1
    return s


def expected_flash(stock, kojot):
    exp = bytearray(b"\xff" * FLASH_SIZE)
    exp[:len(kojot)] = kojot
    exp[0x418:0x440] = stock[0x418:0x440]
    return bytes(exp)


def uart_text(board):
    return board.uart.decode("latin1").replace("\r", "")


def install(stock, img, cut_after=None, label=""):
    """Full path from a stock unit; returns (board, log of resets)."""
    spi = stock_app_receive(img)
    board = Board(stock, spi)
    sram = mailbox_upgrade(bytes(0x10000))
    board.rsr = 0x20                            # the app restarts with a soft reset
    board.cut_after = cut_after
    log = []
    for step in range(12):
        why, sram = run(board, sram)
        log.append(why)
        if why == "power cut":
            board.power_cut, board.cut_after = False, None
            sram = bytes(0x10000)               # SRAM lost
            board.rsr = 0x08
            if board.flash[4:8] not in (stock[4:8], b"\xff" * 4):
                log.append("Kojot bootloader in place (not emulated)")
                break
            continue
        if why != "soft reset":
            break
        board.rsr = 0x20
        # stop once the Kojot bootloader is in place: it is not part of this test
        if board.flash[4:8] != stock[4:8]:
            break
    return board, log


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    stock = open(sys.argv[1], "rb").read()
    kojot = open(sys.argv[2], "rb").read()
    img = open(sys.argv[3], "rb").read()
    exp = expected_flash(stock, kojot)
    fails = 0

    print("case 1: normal install")
    board, log = install(stock, img)
    print("  resets:", log)
    print("  UART:", uart_text(board).strip().replace("\n", " | ")[:600])
    ok = bytes(board.flash) == exp
    print("  flash matches kojot-flash.bin + unit data:", ok)
    fails += not ok

    # flash operation numbers of the phases, from the normal run
    total = board.cfm_ops
    inst_start = [n for n, p in board.erases if p == 0x4000][-1]   # installer: slot A
    page0 = [n for n, p in board.erases if p == 0][-1]
    payload_erase = [n for n, p in board.erases if p == 0x24000][-1]
    cuts = {
        "stock bootloader copying the image": inst_start // 2,
        "installer writing slot A": inst_start + 3000,
        "installer erasing old stock code": page0 - 20,
        "installer erasing the payload copy": payload_erase + 3,
    }
    for what, cut in cuts.items():
        print(f"case 2: power cut while {what} (flash op {cut} of {total})")
        board, log = install(stock, img, cut_after=cut)
        ok = bytes(board.flash) == exp
        if not ok and log[-1].startswith("Kojot bootloader"):
            # cut during the last step: Kojot (boot + slot A) is complete,
            # leftovers of the payload copy in slot B must not look valid
            ok = board.flash[:0x24000] == exp[:0x24000] and board.flash[0x24000:0x24004] != b"KAPP"
        print("  resets:", log, "->", "OK" if ok else "MISMATCH")
        fails += not ok
    print("case 2b: power cut right after page 0 is erased (the known unsafe window)")
    board, log = install(stock, img, cut_after=page0 + 1)
    print("  resets:", log, "-> bricked as expected" if board.flash[0:8] == b"\xff" * 8
          else "-> survived")

    print("case 3: damaged Kojot image inside the payload")
    bad = bytearray(img)
    # flip one payload byte far into the Kojot image, then fix the stock CRC
    # so that the stock code accepts it and only our CRC-32 can notice
    dcrc = struct.unpack(">H", bad[2:4])[0]
    plain = bytearray(b ^ dcrc for b in bad[32:])
    plain[0x24040 - 0x2000 + 0x5000] ^= 0x01
    ncrc = crc8(plain)
    hdr = bytearray(bad[:32])
    hdr[2:4] = struct.pack(">H", ncrc)
    hdr[0:2] = b"\0\0"
    hdr[0:2] = struct.pack(">H", crc8(hdr))
    bad = bytes(hdr) + bytes(b ^ ncrc for b in plain)
    board, log = install(stock, bad)
    text = uart_text(board)
    ok = text.count("Image CRC mismatch") == 4 and "Retries used up" in text and \
        board.flash[0:0x2000] == stock[0:0x2000]
    print("  resets:", log)
    print("  retried 3 times then stopped, stock bootloader untouched:", ok)
    fails += not ok

    print("FAIL" if fails else "ALL OK")
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
