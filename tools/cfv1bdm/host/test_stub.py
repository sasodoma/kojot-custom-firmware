"""Runs the RAM flash routine (FLASH_STUB in cfv1bdm.py) in an emulated
ColdFire (unicorn, CFV4E core) against a model of the MCF51CN128 flash
controller: erase all sectors, program 16 KB, check an error is reported.

    python -m venv venv && venv/bin/pip install unicorn pyserial
    venv/bin/python test_stub.py
"""
import os
import struct

from unicorn import Uc, UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_HOOK_INTR, UC_HOOK_MEM_WRITE
from unicorn.m68k_const import (UC_CPU_M68K_CFV4E, UC_M68K_REG_A0, UC_M68K_REG_A1, UC_M68K_REG_D0,
                                UC_M68K_REG_D1, UC_M68K_REG_D3, UC_M68K_REG_D4, UC_M68K_REG_SR)

import cfv1bdm as T

PERIPH = 0xFFFF8000


class Flash:
    def __init__(self):
        self.mem = bytearray(os.urandom(T.FLASH_SIZE))
        self.latch = None
        self.cmd = 0
        self.fail_at = None
        self.fstat = 0xC0
        self.kicks = 0

    def rd(self, uc, off, size, _):
        return self.fstat if PERIPH + off == 0xFFFF82E5 else 0

    def wr(self, uc, off, size, value, _):
        a = PERIPH + off
        if a == 0xFFFF8100:
            self.kicks += 1
        elif a == 0xFFFF82E6:
            self.cmd = value
        elif a == 0xFFFF82E5:
            if value & 0x30:
                self.fstat &= ~(value & 0x30)
            if value & 0x80:
                addr, data = self.latch
                if addr == self.fail_at:
                    self.fstat |= 0x20
                elif self.cmd == 0x40:
                    base = addr & ~0x3FF
                    self.mem[base:base + 0x400] = b"\xff" * 0x400
                elif self.cmd == 0x20:
                    old = struct.unpack_from(">I", self.mem, addr)[0]
                    struct.pack_into(">I", self.mem, addr, old & data)
                uc.mem_write(addr & ~0x3FF, bytes(self.mem[addr & ~0x3FF:(addr & ~0x3FF) + 0x400]))

    def on_write(self, uc, access, addr, size, value, _):
        if addr < T.FLASH_SIZE:
            assert size == 4
            self.latch = (addr, value)


def run(fl, cmd, addr, count, step, data):
    uc = Uc(UC_ARCH_M68K, UC_MODE_BIG_ENDIAN, UC_CPU_M68K_CFV4E)
    uc.mem_map(0, T.FLASH_SIZE)
    uc.mem_write(0, bytes(fl.mem))
    uc.mem_map(T.RAM_BASE, 0x8000)
    uc.mmio_map(PERIPH, 0x8000, fl.rd, None, fl.wr, None)
    uc.hook_add(UC_HOOK_MEM_WRITE, fl.on_write, begin=0, end=T.FLASH_SIZE - 1)
    stop = {}

    def intr(uc, n, _):
        stop["n"] = n
        uc.emu_stop()

    uc.hook_add(UC_HOOK_INTR, intr)
    uc.mem_write(T.STUB_AT, T.FLASH_STUB)
    uc.mem_write(T.BUF_AT, data)
    for r, v in ((UC_M68K_REG_A0, T.BUF_AT), (UC_M68K_REG_A1, addr), (UC_M68K_REG_D1, count),
                 (UC_M68K_REG_D3, cmd), (UC_M68K_REG_D4, step), (UC_M68K_REG_SR, 0x2700)):
        uc.reg_write(r, v)
    uc.emu_start(T.STUB_AT, 0xFFFFFFFF, count=10_000_000)
    assert stop, "routine did not halt"
    return uc.reg_read(UC_M68K_REG_D0), uc.reg_read(UC_M68K_REG_A1)


def main():
    fl = Flash()
    assert run(fl, 0x40, 0, 128, 0x400, b"\xff" * 512) == (0, T.FLASH_SIZE)
    assert fl.mem == b"\xff" * T.FLASH_SIZE and fl.kicks == 256
    data = os.urandom(T.BUF_SIZE)
    assert run(fl, 0x20, 0x1000, len(data) // 4, 4, data) == (0, 0x1000 + len(data))
    assert fl.mem[0x1000:0x1000 + len(data)] == data
    assert fl.mem[:0x1000] == b"\xff" * 0x1000 and fl.mem[0x5000:] == b"\xff" * (T.FLASH_SIZE - 0x5000)
    fl.fail_at = 0x2000
    assert run(fl, 0x40, 0, 128, 0x400, b"\xff" * 512) == (1, 0x2000)
    print("FLASH STUB TESTS PASSED")


if __name__ == "__main__":
    main()
