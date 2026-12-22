#!/usr/bin/env python3
"""
PC smoke test for the F28 build (MCF51CN128): boots build/f28/kojot-f28-flash.bin
in an emulated ColdFire (unicorn, CFV4E core standing in for the V1 core)
with simple models of the SIM, MCG, TPM1, SCI1, flash controller and FEC.

Checks: bootloader picks slot A, the firmware starts, switches to the PLL,
prints its banner on SCI1, answers console commands, writes the config
to flash with 'save', 'reboot' ends in a privilege violation (an ILOP
reset on the real chip), and the saved config loads on the next start.
There are no switch chips, so MDIO reads fail and the firmware says so.

    python -m venv venv && venv/bin/pip install unicorn
    venv/bin/python test/f28emu.py build/f28/kojot-f28-flash.bin [f28-stock.bin]
"""
import struct
import sys

from unicorn import Uc, UcError, UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_HOOK_INTR, UC_HOOK_MEM_WRITE, UC_HOOK_CODE
from unicorn.m68k_const import UC_CPU_M68K_CFV4E, UC_M68K_REG_PC, UC_M68K_REG_A7, UC_M68K_REG_SR

FLASH = 0x20000
RAM, RAM_SIZE = 0x800000, 0x6000
PERIPH = 0xFFFF8000


class Board:
    def __init__(self, flash, commands):
        self.flash = bytearray(flash)
        self.r = {}
        self.out = bytearray()
        self.rx = bytearray()
        self.commands = list(commands)
        self.tpm = 0
        self.latch = None
        self.flash_ops = []
        self.reset = None

    # ---------------------------------------------------------------- MMIO
    def rd(self, uc, off, size, _):
        a = PERIPH + off
        if size == 4 or size == 2:          # FEC registers
            if a == 0xFFFFE024:              # ECR: reset bit self-clears
                return self.r.get(a, 0) & ~1
            if a == 0xFFFFE040:              # MMFR: no PHY answers
                return (self.r.get(a, 0) & 0xFFFF0000) | 0xFFFF
            return self.r.get(a, 0)
        if a == 0xFFFF8100:                  # SRS
            return self.r.get("srs", 0x82)
        if a == 0xFFFF8106:
            return 0x0C
        if a == 0xFFFF8107:
            return 0x2F
        if a == 0xFFFF8243:                  # MCGSC from the control registers
            c1, c2, c3 = (self.r.get(x, d) for x, d in ((0xFFFF8240, 0x04), (0xFFFF8241, 0x40), (0xFFFF8244, 0x01)))
            v = 0x40                         # LOCK
            if c2 & 0x04:
                v |= 0x02                    # OSCINIT
            if c1 & 0x04:
                v |= 0x10                    # IREFST
            if c3 & 0x40:
                v |= 0x20                    # PLLST
            clks = c1 >> 6
            v |= {0: 0x0C if c3 & 0x40 else 0x00, 1: 0x04, 2: 0x08}.get(clks, 0)
            return v
        if a == 0xFFFF8261:                  # TPM1CNTH: time moves on each read
            self.tpm = (self.tpm + 4) & 0xFFFF
            self.cntl = self.tpm & 0xFF
            return self.tpm >> 8
        if a == 0xFFFF8262:
            return getattr(self, "cntl", 0)
        if a == 0xFFFF8164:                  # SCI1S1: TDRE TC, RDRF if input waits
            if not self.rx and self.commands and self.out.endswith(b"> "):
                self.rx += self.commands.pop(0).encode() + b"\r"
            return 0xC0 | (0x20 if self.rx else 0)
        if a == 0xFFFF8167:
            return self.rx.pop(0) if self.rx else 0
        if a == 0xFFFF82E5:                  # FSTAT: idle, command done
            return 0xC0
        if a == 0xFFFF82E0:
            return self.r.get(a, 0) | (0x80 if a in self.r else 0)
        return self.r.get(a, 0)

    def wr(self, uc, off, size, value, _):
        a = PERIPH + off
        if a == 0xFFFF8167:
            self.out.append(value & 0xFF)
            return
        if a == 0xFFFFE040:                  # MMFR: transfer done at once
            self.r[0xFFFFE004] = self.r.get(0xFFFFE004, 0) | 0x00800000
        if a == 0xFFFFE004:                  # EIR: write 1 to clear
            self.r[a] = self.r.get(a, 0) & ~value
            return
        if a == 0xFFFF82E5 and value & 0x80:
            self.flash_launch(uc)
            return
        if a == 0xFFFF82E0 and a in self.r:
            return                           # FCDIV is write-once
        self.r[a] = value

    # --------------------------------------------------------------- flash
    def flash_write(self, uc, access, addr, size, value, _):
        if addr < FLASH:
            assert size == 4 and addr % 4 == 0, f"flash write {size} bytes at {addr:#x}"
            self.latch = (addr, value)

    def flash_launch(self, uc):
        cmd = self.r.get(0xFFFF82E6)
        addr, value = self.latch
        if cmd == 0x40:                      # sector erase, 1 KB
            base = addr & ~0x3FF
            self.flash[base:base + 0x400] = b"\xff" * 0x400
            self.flash_ops.append(("erase", base))
        elif cmd == 0x20:
            old = struct.unpack_from(">I", self.flash, addr)[0]
            struct.pack_into(">I", self.flash, addr, old & value)
            self.flash_ops.append(("prog", addr))
        else:
            raise AssertionError(f"flash command {cmd}")
        uc.mem_write(addr & ~0x3FF, bytes(self.flash[addr & ~0x3FF:(addr & ~0x3FF) + 0x400]))


def movec_cpucr(flash):
    """QEMU knows no CPUCR (control register 0x802): the MOVECs that write
    it get skipped (not patched: the bootloader checks the slot CRC)."""
    out, i = [], flash.find(b"\x4e\x7b\x08\x02")
    while i >= 0:
        if i % 2 == 0:
            out.append(i)
        i = flash.find(b"\x4e\x7b\x08\x02", i + 1)
    return out


def skip4(uc, addr, size, _):
    uc.reg_write(UC_M68K_REG_PC, addr + 4)


def run(board, max_insn=300_000_000):
    uc = Uc(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_CPU_M68K_CFV4E)
    uc.mem_map(0, FLASH)
    uc.mem_write(0, bytes(board.flash))
    for a in movec_cpucr(board.flash):
        uc.hook_add(UC_HOOK_CODE, skip4, begin=a, end=a)
    uc.mem_map(RAM, 0x8000)                  # 24 KB RAM (+ slack for page size)
    uc.mmio_map(PERIPH, 0x8000, board.rd, None, board.wr, None)
    uc.hook_add(UC_HOOK_MEM_WRITE, board.flash_write, begin=0, end=FLASH - 1)

    def on_intr(uc, intno, _):
        pc = uc.reg_read(UC_M68K_REG_PC)
        board.reset = f"exception {intno} at {pc:#x}"
        uc.emu_stop()

    uc.hook_add(UC_HOOK_INTR, on_intr)
    sp, pc = struct.unpack(">II", board.flash[0:8])
    uc.reg_write(UC_M68K_REG_A7, sp)
    uc.reg_write(UC_M68K_REG_SR, 0x2700)
    try:
        uc.emu_start(pc, 0xFFFFFFFF, count=max_insn)
    except UcError as e:
        board.reset = f"{e} at {uc.reg_read(UC_M68K_REG_PC):#x}"
    return board.reset or f"instruction limit at pc {uc.reg_read(UC_M68K_REG_PC):#x}"


def main():
    img = open(sys.argv[1], "rb").read()
    flash = bytearray(b"\xff" * FLASH)
    flash[:len(img)] = img
    if len(sys.argv) > 2:
        stock = open(sys.argv[2], "rb").read()
        flash[0x3E0:0x400] = stock[0x3E0:0x400]
    b = Board(flash, ["info", "gpio", "md 0x805f00 64", "save", "reboot"])
    why = run(b)
    text = b.out.decode("latin1").replace("\r", "")
    print(text)
    print("----\nstopped:", why)
    print("flash ops:", len(b.flash_ops), b.flash_ops[:3])
    ok = True

    def check(cond, msg):
        nonlocal ok
        print(("ok   " if cond else "FAIL ") + msg)
        ok &= bool(cond)

    check("Kojot switch firmware 0.11" in text and "for F28 (MCF51CN128)" in text, "banner")
    check("clock 50 MHz" in text, "PLL at 50 MHz")
    check("web UI: http://192.168.1.215/" in text, "reached the main loop")
    check("saved" in text and ("erase", 0x1F000) in b.flash_ops, "config saved at 0x1F000")
    check(why.startswith("exception 8"), "reboot by privilege violation (ILOP reset on the chip)")
    if len(sys.argv) > 2:
        check("MAC 00:d0:50:42:14:c5" in text, "MAC from unit data")

    # second start after the reset: the saved config must load
    b2 = Board(b.flash, ["info"])
    b2.r["srs"] = 0x10
    run(b2, max_insn=60_000_000)
    text2 = b2.out.decode("latin1").replace("\r", "")
    check("reset cause: software" in text2, "reset cause after reboot")
    check("config loaded from flash" in text2, "saved config loads after reboot")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
