"""Offline test: runs cfv1bdm.py against a simulated probe + MCF51CN128 (no hardware).

    python test_mock.py
"""
import os
import struct
import sys
import tempfile

import cfv1bdm as T


class FakeTarget:
    def __init__(self, secured=False):
        self.flash = bytearray(os.urandom(T.FLASH_SIZE))
        self.ram = bytearray(T.RAM_SIZE)
        self.regs = [0] * 16
        self.cregs = {T.CREG_PC: 0x00000410, T.CREG_SR: 0x2700, T.CREG_VBR: 0}
        self.xcsr = T.XCSR_ENBDM | (T.XCSR_SEC if secured else 0)
        self.halted = False
        self.ack = False
        self.dump_addr = 0
        self.erased = False
        self.io = {}
        self.stub_runs = []

    def rd(self, a, size):
        if a < T.FLASH_SIZE:
            return int.from_bytes(self.flash[a:a + size], "big")
        if T.RAM_BASE <= a < T.RAM_BASE + T.RAM_SIZE:
            o = a - T.RAM_BASE
            return int.from_bytes(self.ram[o:o + size], "big")
        if a == T.SDID and size == 2:
            return 0x1C2F
        if a == T.FCDIV and size == 1:
            return self.io.get(a, 0) | (T.FCDIV_FDIVLD if a in self.io else 0)
        return 0

    def wr(self, a, size, v):
        if T.RAM_BASE <= a < T.RAM_BASE + T.RAM_SIZE:
            o = a - T.RAM_BASE
            self.ram[o:o + size] = v.to_bytes(size, "big")
        elif a < T.FLASH_SIZE:
            raise RuntimeError("direct flash write")
        elif a == T.FCDIV:
            assert a not in self.io, "FCDIV written twice"
            self.io[a] = v

    def run_stub(self):
        """What the RAM flash routine does (its machine code is checked in
        the firmware's test/, here only its effect)."""
        assert self.ram[:len(T.FLASH_STUB)] == T.FLASH_STUB and T.FCDIV in self.io
        a0, a1, cnt, cmd, step = (self.regs[i] for i in (8, 9, 1, 3, 4))
        self.stub_runs.append((cmd, a1, cnt))
        for i in range(cnt):
            o = a0 - T.RAM_BASE + 4 * i
            w = self.ram[o:o + 4]
            if cmd == 0x40:
                base = a1 & ~0x3FF
                self.flash[base:base + 0x400] = b"\xff" * 0x400
            else:
                assert cmd == 0x20 and a1 % 4 == 0
                self.flash[a1:a1 + 4] = bytes(x & y for x, y in zip(self.flash[a1:a1 + 4], w))
            a1 += step
        self.regs[0], self.regs[2], self.regs[9] = 0, 0xC0, a1
        self.halted = True


class FakeSerial:
    """Implements the probe's USB framing and commands on top of FakeTarget."""

    def __init__(self, target):
        self.t = target
        self.out = bytearray()
        self.dtr = True
        self.bdc = 0
        self.ack = False
        self.pins = (5, 6)

    def reset_input_buffer(self): pass
    def close(self): pass

    def read(self, n):
        d, self.out[:] = bytes(self.out[:n]), self.out[n:]
        return d

    def write(self, frame):
        assert frame[0] == 0xA5
        cmd, n = frame[1], struct.unpack("<H", frame[2:4])[0]
        p = frame[4:4 + n]
        assert len(p) == n
        st, data = self.handle(cmd, bytes(p))
        self.out += struct.pack("<BBH", 0x5A, st, len(data)) + data

    def bdm(self, flags, nrx, tx):
        t, c = self.t, tx[0]
        if not self.bdc:
            return 3, b""
        if c == T.V1_WRITE_XCSR and tx[1] & 0x02:
            return 7, b""
        noack = c in (T.V1_READ_XCSR, T.V1_READ_CSR2, T.V1_READ_CSR3,
                      T.V1_WRITE_XCSR, T.V1_WRITE_CSR2, T.V1_WRITE_CSR3)
        if flags & 1 and self.ack and noack:
            return 2, b""
        L = lambda i: int.from_bytes(tx[i:i + 4], "big")
        v, size = None, 4
        if c == T.V1_ACK_ENABLE:
            t.ack = True
        elif c == T.V1_READ_XCSR:
            v, size = t.xcsr | (T.XCSR_HALT if t.halted else 0), 1
        elif c in (T.V1_READ_CSR2, T.V1_READ_CSR3):
            v, size = 0, 1
        elif c == T.V1_WRITE_XCSR:
            t.xcsr = (t.xcsr & T.XCSR_SEC) | (tx[1] & 0x05)
        elif c == T.V1_BACKGROUND:
            t.halted = True
        elif c == T.V1_GO:
            t.halted = False
            if t.cregs.get(T.CREG_PC) == T.STUB_AT:
                t.run_stub()
        elif c & 0xF0 == T.V1_READ_RN:
            v = t.regs[c & 15]
        elif c & 0xF0 == T.V1_WRITE_RN:
            t.regs[c & 15] = L(1)
        elif c & 0xF0 == T.V1_READ_CREG:
            v = t.cregs.get(c & 15, 0)
        elif c & 0xF0 == T.V1_WRITE_CREG:
            t.cregs[c & 15] = L(1)
        else:
            return 2, b""
        if v is None:
            return 0, b""
        return 0, v.to_bytes(size, "big")[:nrx]

    def mem(self, size, addr, count, data=None):
        t = self.t
        if not self.bdc:
            return 3, b""
        if t.xcsr & T.XCSR_SEC:
            return (0, bytes(size * count)) if data is None else (0, b"")
        if data is None:
            return 0, b"".join(t.rd(addr + i * size, size).to_bytes(size, "big") for i in range(count))
        for i in range(0, len(data), size):
            t.wr(addr + i, size, int.from_bytes(data[i:i + size], "big"))
        return 0, b""

    def handle(self, cmd, p):
        t = self.t
        if cmd == T.CMD_INFO:
            return 0, b"PICO-CFV1BDM mock\0" + struct.pack("<IBBB", self.bdc, *self.pins, self.ack)
        if cmd == T.CMD_SET_PINS:
            self.pins = (p[0], p[1])
            return 0, b""
        if cmd == T.CMD_PINS:
            return 0, struct.pack("<I", 3)
        if cmd == T.CMD_RESET:
            mode = p[0]
            if mode in (T.SOFT_HALT, T.SOFT_RUN) and not self.bdc:
                return 3, b""
            t.halted = mode in (T.RESET_HALT, T.SOFT_HALT)
            self.ack = t.ack = False
            return 0, b""
        if cmd == T.CMD_HOLD_BKGD:
            t.halted, self.ack, t.ack = True, False, False
            return 0, b""
        if cmd == T.CMD_SYNC:
            self.bdc = 8_000_000
            return 0, struct.pack("<II", self.bdc, 2000)
        if cmd == T.CMD_SET_BDC:
            self.bdc = struct.unpack("<I", p)[0]
            return 0, b""
        if cmd == T.CMD_SET_ACK:
            self.ack = bool(p[0])
            return 0, b""
        if cmd == T.CMD_BDM:
            return self.bdm(p[0], p[1], p[2:])
        if cmd == T.CMD_READ_MEM:
            size, addr, count = struct.unpack("<BII", p)
            return self.mem(size, addr, count)
        if cmd == T.CMD_WRITE_MEM:
            size, addr = struct.unpack("<BI", p[:5])
            return self.mem(size, addr, 0, p[5:])
        return 6, b""


def run(target, *args):
    # the real probe keeps its state (BDC clock, ACK mode) between tool runs
    fake = target.__dict__.setdefault("probe", FakeSerial(target))
    orig = T.Probe.__init__

    def init(self, port, timeout=5.0):
        self.ser = fake

    T.Probe.__init__ = init
    try:
        T.main(["--port", "mock"] + list(args))
    finally:
        T.Probe.__init__ = orig


def main():
    tgt = FakeTarget()
    d = tempfile.mkdtemp()
    run(tgt, "info")
    run(tgt, "connect")
    assert tgt.halted and tgt.ack
    run(tgt, "regs")
    run(tgt, "write", "0x800010", "deadbeefcafebabe")
    run(tgt, "read", "0x800010", "8")
    assert tgt.ram[0x10:0x18] == bytes.fromhex("deadbeefcafebabe")
    backup = os.path.join(d, "f28.bin")
    run(tgt, "dump", backup)
    assert open(backup, "rb").read() == bytes(tgt.flash)
    run(tgt, "verify", backup)
    run(tgt, "connect", "--soft")
    run(tgt, "connect", "--por", "0.1")
    run(tgt, "--bkgd-pin", "2", "--reset-pin", "3", "dump", os.path.join(d, "ram.bin"), "--ram")
    img = bytearray(os.urandom(0x1000))
    img[0:4] = struct.pack(">I", 0x806000)
    rf = os.path.join(d, "img.bin")
    open(rf, "wb").write(img)
    run(tgt, "run-ram", rf)
    assert tgt.ram[:len(img)] == img and tgt.cregs[T.CREG_PC] == 0x800400
    assert tgt.regs[15] == 0x806000 and not tgt.halted
    # BDM disabled at start: connect must enable it
    t2 = FakeTarget()
    t2.xcsr = 0
    run(t2, "connect")
    assert t2.xcsr & T.XCSR_ENBDM
    # secured part: dump must refuse
    t3 = FakeTarget(secured=True)
    try:
        run(t3, "dump", os.path.join(d, "sec.bin"))
        raise AssertionError("secured dump not refused")
    except SystemExit as e:
        assert "secured" in str(e).lower()
    assert not t3.erased
    # flash programming: image without unit data keeps the chip's MAC/trim
    t4 = FakeTarget()
    unit = bytes.fromhex("00d0504214c5000400040002") + b"\xff" * 18 + b"\x01\x9b"
    t4.flash[0x3E0:0x400] = unit
    fw = bytearray(b"\xff" * 0xB200)
    fw[0:8] = struct.pack(">II", 0x805F00, 0x410)
    fw[0x410:0x1000] = os.urandom(0x1000 - 0x410)
    fw[0x1000:0xB200] = os.urandom(0xA200)
    ff = os.path.join(d, "kojot-f28-flash.bin")
    open(ff, "wb").write(fw)
    run(t4, "flash", ff)
    exp = bytearray(fw) + b"\xff" * (T.FLASH_SIZE - len(fw))
    exp[0x3E0:0x400] = unit
    assert t4.flash == exp, "flash content"
    assert t4.stub_runs[0] == (0x40, 0, 128) and not t4.halted
    assert t4.io[T.FCDIV] == T.fcdiv_for(8_000_000)[0]
    # an image that would secure the chip is refused before touching it
    fw[0x40F] = 0xFE
    open(ff, "wb").write(fw)
    t5 = FakeTarget()
    try:
        run(t5, "flash", ff)
        raise AssertionError("securing image not refused")
    except SystemExit as e:
        assert "SECURE" in str(e)
    assert not t5.stub_runs
    # no MAC anywhere: refused unless --force
    fw[0x40F] = 0xFF
    open(ff, "wb").write(fw)
    t6 = FakeTarget()
    t6.flash[0x3E0:0x400] = b"\xff" * 32
    try:
        run(t6, "flash", ff)
        raise AssertionError("missing MAC not refused")
    except SystemExit as e:
        assert "MAC" in str(e)
    print("\nALL MOCK TESTS PASSED")


if __name__ == "__main__":
    sys.exit(main())
