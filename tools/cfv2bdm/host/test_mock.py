"""Offline test: runs cfv2bdm.py against a simulated probe + MCF5225x (no hardware).

    python test_mock.py
"""
import os
import struct
import sys
import tempfile

import cfv2bdm as T


class FakeTarget:
    def __init__(self):
        self.flash = bytearray(os.urandom(T.FLASH_SIZE))
        self.flash[0x400:0x418] = bytes(24)          # unsecured config field
        self.ram = bytearray(T.RAM_SIZE)
        self.regs = [0] * 16
        self.cregs = {T.CREG_PC: 0x00000400, T.CREG_SR: 0x2700, T.CREG_VBR: 0,
                      T.CREG_FLASHBAR: 0x61, T.CREG_RAMBAR: 0x20000021}
        self.csr = T.CSR_HALT
        self.io = {}
        self.ustat = T.CFM_CBEIF | T.CFM_CCIF
        self.pending_cmd = None
        self.last_backdoor = 0

    # memory model (big-endian)
    def rd(self, a, size):
        if a < T.FLASH_SIZE:
            return int.from_bytes(self.flash[a:a + size], "big")
        if T.RAM_BASE <= a < T.RAM_BASE + T.RAM_SIZE:
            o = a - T.RAM_BASE
            return int.from_bytes(self.ram[o:o + size], "big")
        if a == T.CFMUSTAT:
            return self.ustat
        if a == T.CIR:
            return 0x2480 | 1
        return self.io.get((a, size), 0)

    def wr(self, a, size, v):
        if T.RAM_BASE <= a < T.RAM_BASE + T.RAM_SIZE:
            o = a - T.RAM_BASE
            self.ram[o:o + size] = v.to_bytes(size, "big")
        elif T.FLASH_BACKDOOR <= a < T.FLASH_BACKDOOR + T.FLASH_SIZE:
            self.last_backdoor = (a - T.FLASH_BACKDOOR, v)
        elif a == T.CFMCMD:
            self.pending_cmd = v
        elif a == T.CFMUSTAT:
            if v & T.CFM_CBEIF and self.pending_cmd is not None:
                self.exec_cfm()
        elif a == T.CFMCLKD:
            self.io[(a, 1)] = v | 0x80
        elif a < T.FLASH_SIZE:
            raise RuntimeError("direct flash write")
        else:
            self.io[(a, size)] = v

    def exec_cfm(self):
        cmd, self.pending_cmd = self.pending_cmd, None
        off, v = self.last_backdoor
        if cmd == T.CFM_CMD_MASS_ERASE:
            self.flash[:] = b"\xFF" * T.FLASH_SIZE
        elif cmd == T.CFM_CMD_PROGRAM:
            old = int.from_bytes(self.flash[off:off + 4], "big")
            self.flash[off:off + 4] = (old & v).to_bytes(4, "big")
        elif cmd == T.CFM_CMD_BLANK:
            self.ustat |= T.CFM_BLANK if self.flash.count(0xFF) == T.FLASH_SIZE else 0
            return
        self.ustat = T.CFM_CBEIF | T.CFM_CCIF


class FakeSerial:
    """Implements the probe's USB framing and commands on top of FakeTarget."""
    def __init__(self, target):
        self.t = target
        self.out = bytearray()
        self.dtr = True
        self.speed = 250000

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
        st, data = self.handle(cmd, p)
        self.out += struct.pack("<BBH", 0x5A, st, len(data)) + data

    def bdm(self, w, nin):
        t, c = self.t, w[0]
        L = lambda i: (w[i] << 16) | w[i + 1]
        if c & 0xFFF0 == T.CF_RAREG:
            v = t.regs[c & 15]
        elif c & 0xFFF0 == T.CF_WAREG:
            t.regs[c & 15] = L(1); v = None
        elif c == T.CF_RCREG:
            v = t.cregs.get(w[2], 0)
        elif c == T.CF_WCREG:
            t.cregs[w[2]] = L(3); v = None
        elif c & 0xFFE0 == T.CF_RDMREG:
            v = t.csr
        elif c & 0xFFE0 == T.CF_WDMREG:
            t.csr = L(1); v = None
        elif c == T.CF_GO:
            return 4, b""
        else:
            return 3, b""
        if v is None:
            return 0, b""
        return 0, struct.pack("<2H", v >> 16, v & 0xFFFF)[:2 * nin]

    def handle(self, cmd, p):
        t = self.t
        if cmd == T.CMD_INFO:
            return 0, b"PICO-CFBDM mock\0" + struct.pack("<I", self.speed)
        if cmd == T.CMD_SET_SPEED:
            self.speed = struct.unpack("<I", p)[0]
            return 0, p
        if cmd in (T.CMD_RESET, T.CMD_HALT, T.CMD_RESYNC, T.CMD_SET_TIMEOUT, T.CMD_EZ_EXIT):
            return 0, b""
        if cmd == T.CMD_PINS:
            return 0, struct.pack("<I", 0b11110)
        if cmd == T.CMD_MEASURE_CLK:
            return 0, struct.pack("<I", 8000000)
        if cmd == T.CMD_BDM:
            nin = p[0]
            w = struct.unpack(f"<{(len(p) - 1) // 2}H", p[1:])
            return self.bdm(w, nin)
        if cmd == T.CMD_READ_MEM:
            size, addr, count = struct.unpack("<BII", p)
            return 0, b"".join(t.rd(addr + i * size, size).to_bytes(size, "big") for i in range(count))
        if cmd == T.CMD_WRITE_MEM:
            size, addr = struct.unpack("<BI", p[:5])
            d = p[5:]
            for i in range(0, len(d), size):
                t.wr(addr + i, size, int.from_bytes(d[i:i + size], "big"))
            return 0, b""
        if cmd == T.CMD_CFM_PROGRAM:
            bd, us, cm = struct.unpack("<III", p[:12])
            d = p[12:]
            for i in range(0, len(d), 4):
                t.wr(bd + i, 4, int.from_bytes(d[i:i + 4], "big"))
                t.wr(cm, 1, T.CFM_CMD_PROGRAM)
                t.wr(us, 1, T.CFM_CBEIF)
            return 0, struct.pack("<I", len(d) // 4)
        if cmd == T.CMD_EZ_ENTER:
            return 0, struct.pack("<I", 500000)
        if cmd == T.CMD_EZ_XFER:
            nrx = struct.unpack("<H", p[:2])[0]
            tx = p[2:]
            if tx[0] == T.EZ_RDSR:
                return 0, b"\x00"
            if tx[0] == T.EZ_READ:
                a = int.from_bytes(tx[1:4], "big")
                return 0, bytes(t.flash[a:a + nrx])
        return 6, b""


def run(target, *args):
    fake = FakeSerial(target)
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
    run(tgt, "regs")
    run(tgt, "write", "0x20000010", "deadbeefcafebabe")
    run(tgt, "read", "0x20000010", "8")
    assert tgt.ram[0x10:0x18] == bytes.fromhex("deadbeefcafebabe")

    ramimg = bytearray(os.urandom(0x2000))
    ramimg[0:4] = struct.pack(">I", 0x20010000)
    rf = os.path.join(d, "ram.bin")
    open(rf, "wb").write(ramimg)
    run(tgt, "run-ram", rf, "--pc", "0x20000400")
    assert tgt.ram[:len(ramimg)] == ramimg
    assert tgt.cregs[T.CREG_PC] == 0x20000400 and tgt.cregs[T.CREG_VBR] == 0x20000000
    assert tgt.regs[15] == 0x20010000

    backup = os.path.join(d, "backup.bin")
    run(tgt, "dump", backup)
    assert open(backup, "rb").read() == bytes(tgt.flash)
    run(tgt, "verify", backup)

    ez = os.path.join(d, "ez.bin")
    run(tgt, "ez-dump", ez)
    assert open(ez, "rb").read() == bytes(tgt.flash)

    img = bytearray(os.urandom(100000))
    img[0x400:0x418] = bytes(24)
    imgf = os.path.join(d, "new.bin")
    open(imgf, "wb").write(img)
    run(tgt, "program", imgf, "--yes")
    assert bytes(tgt.flash[:len(img)]) == bytes(img)
    assert tgt.flash[len(img):].count(0xFF) == T.FLASH_SIZE - len(img)

    sec = bytearray(img)
    sec[0x414:0x418] = struct.pack(">I", T.SEC_MAGIC)
    open(imgf, "wb").write(sec)
    try:
        run(tgt, "program", imgf, "--yes")
        raise AssertionError("secure image was not refused")
    except SystemExit as e:
        assert "SECURE" in str(e)

    assert T.cfm_divider(8_000_000) == (19, 200_000.0) or 150e3 <= 4e6 / (T.cfm_divider(8e6)[0] + 1) <= 200e3
    print("\nALL MOCK TESTS PASSED")


if __name__ == "__main__":
    sys.exit(main())
