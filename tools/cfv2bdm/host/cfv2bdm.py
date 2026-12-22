#!/usr/bin/env python3
"""Host tool for the Pico ColdFire V2 BDM probe (MCF5225x).

Examples:
    python cfv2bdm.py info
    python cfv2bdm.py connect               # reset into halt, identify chip, show security
    python cfv2bdm.py dump backup.bin       # read 512 KB flash twice and compare
    python cfv2bdm.py regs
    python cfv2bdm.py read 0x20000000 64
"""
import argparse
import hashlib
import struct
import sys
import time

try:
    import serial
    import serial.tools.list_ports
except ImportError:  # pragma: no cover
    serial = None

# ---------------------------------------------------------------- protocol
CMD_INFO, CMD_SET_SPEED, CMD_PINS, CMD_RESET = 0x01, 0x02, 0x03, 0x04
CMD_HALT, CMD_RESYNC, CMD_SET_TIMEOUT = 0x05, 0x06, 0x07
CMD_BDM, CMD_READ_MEM, CMD_WRITE_MEM, CMD_RAW = 0x10, 0x11, 0x12, 0x13
CMD_EZ_ENTER, CMD_EZ_EXIT, CMD_EZ_XFER = 0x20, 0x21, 0x22
CMD_MEASURE_CLK = 0x30
CMD_CFM_PROGRAM = 0x40

STATUS_TEXT = {
    1: "no connection / unexpected response (check wiring, power, JTAG_EN low, BDM speed)",
    2: "target bus error",
    3: "target says illegal command",
    4: "target not ready (running, or clock too slow for this BDM speed)",
    5: "bad parameters",
    6: "unknown probe command (firmware too old?)",
    7: "flash controller reported ACCERR/PVIOL",
    8: "flash command timeout",
}

# ColdFire BDM command words
CF_NOP, CF_GO = 0x0000, 0x0C00
CF_RDMREG, CF_WDMREG = 0x2D80, 0x2C80
CF_RCREG, CF_WCREG = 0x2980, 0x2880
CF_RAREG, CF_WAREG = 0x2180, 0x2080

# Control registers (RCREG/WCREG numbers)
CREG_VBR, CREG_SR, CREG_PC = 0x801, 0x80E, 0x80F
CREG_FLASHBAR, CREG_RAMBAR = 0xC04, 0xC05

CSR_HALT, CSR_BKPT, CSR_SSM = 1 << 25, 1 << 24, 1 << 4

# MCF5225x memory map (IPSBAR at reset = 0x40000000)
IPSBAR = 0x40000000
FLASH_BASE, FLASH_SIZE = 0x00000000, 512 * 1024
RAM_BASE, RAM_SIZE = 0x20000000, 64 * 1024
FLASH_BACKDOOR = IPSBAR + 0x04000000
CIR = IPSBAR + 0x0011000A
SYNCR = IPSBAR + 0x00120000
SYNSR = IPSBAR + 0x00120002
CCHR = IPSBAR + 0x00120008
CFMMCR = IPSBAR + 0x001D0000
CFMCLKD = IPSBAR + 0x001D0002
CFMSEC = IPSBAR + 0x001D0008
CFMPROT = IPSBAR + 0x001D0010
CFMSACC = IPSBAR + 0x001D0014
CFMDACC = IPSBAR + 0x001D0018
CFMUSTAT = IPSBAR + 0x001D0020
CFMCMD = IPSBAR + 0x001D0024

CFM_CBEIF, CFM_CCIF, CFM_PVIOL, CFM_ACCERR, CFM_BLANK = 0x80, 0x40, 0x20, 0x10, 0x04
CFM_CMD_BLANK, CFM_CMD_PROGRAM, CFM_CMD_PAGE_ERASE, CFM_CMD_MASS_ERASE = 0x05, 0x20, 0x40, 0x41
SEC_MAGIC = 0x4AC8

# EzPort commands
EZ_WREN, EZ_RDSR, EZ_READ, EZ_FAST_READ = 0x06, 0x05, 0x03, 0x0B


class ProbeError(Exception):
    def __init__(self, status, what=""):
        self.status = status
        super().__init__(f"{what}: {STATUS_TEXT.get(status, f'status {status}')}")


class Probe:
    def __init__(self, port, timeout=5.0):
        self.ser = serial.Serial(port, 115200, timeout=timeout)
        self.ser.dtr = True
        time.sleep(0.05)
        self.ser.reset_input_buffer()

    def close(self):
        self.ser.close()

    def call(self, cmd, payload=b"", what=None, allow_status=()):
        if len(payload) > 16400:
            raise ValueError("payload too large")
        self.ser.write(struct.pack("<BBH", 0xA5, cmd, len(payload)) + payload)
        hdr = self._read(4)
        if hdr[0] != 0x5A:
            raise IOError(f"bad response header {hdr.hex()}")
        status, n = hdr[1], struct.unpack("<H", hdr[2:4])[0]
        data = self._read(n)
        if status and status not in allow_status:
            raise ProbeError(status, what or f"command 0x{cmd:02X}")
        return (status, data) if allow_status else data

    def _read(self, n):
        buf = b""
        while len(buf) < n:
            chunk = self.ser.read(n - len(buf))
            if not chunk:
                raise IOError("probe timed out (is the firmware running?)")
            buf += chunk
        return buf

    # ---- probe level
    def info(self):
        d = self.call(CMD_INFO)
        name, rest = d.split(b"\0", 1)
        return name.decode(), struct.unpack("<I", rest[:4])[0]

    def set_speed(self, hz):
        return struct.unpack("<I", self.call(CMD_SET_SPEED, struct.pack("<I", hz)))[0]

    def set_timeout_us(self, us):
        self.call(CMD_SET_TIMEOUT, struct.pack("<I", us))

    def pins(self, bkpt=None, rsti=None):
        mask = (1 if bkpt is not None else 0) | (2 if rsti is not None else 0)
        val = (1 if bkpt else 0) | (2 if rsti else 0)
        s = struct.unpack("<I", self.call(CMD_PINS, bytes([mask, val])))[0]
        return {"DSO": s & 1, "ALLPST": (s >> 1) & 1, "RSTI": (s >> 2) & 1,
                "BKPT": (s >> 3) & 1, "RSTO": (s >> 4) & 1}

    def reset(self, halt=True, hold_ms=50):
        self.call(CMD_RESET, struct.pack("<BH", 1 if halt else 0, hold_ms), "reset")

    def halt(self):
        self.call(CMD_HALT, what="halt")

    def resync(self):
        self.call(CMD_RESYNC, what="resync")

    def measure_clock(self, gate_us=20000):
        return struct.unpack("<I", self.call(CMD_MEASURE_CLK, struct.pack("<I", gate_us)))[0]

    # ---- BDM level
    def bdm(self, words, nin, what="BDM command"):
        d = self.call(CMD_BDM, bytes([nin]) + struct.pack(f"<{len(words)}H", *words), what)
        return list(struct.unpack(f"<{nin}H", d))

    def raw(self, words):
        d = self.call(CMD_RAW, struct.pack(f"<{len(words)}H", *words))
        return list(struct.unpack(f"<{len(words)}I", d))

    @staticmethod
    def _w32(v):
        return [(v >> 16) & 0xFFFF, v & 0xFFFF]

    @staticmethod
    def _l(words):
        return (words[0] << 16) | words[1]

    def read_reg(self, n):          # 0-7 D0-D7, 8-15 A0-A7
        return self._l(self.bdm([CF_RAREG | n], 2, f"read reg {n}"))

    def write_reg(self, n, v):
        self.bdm([CF_WAREG | n] + self._w32(v), 0, f"write reg {n}")

    def read_creg(self, r):
        return self._l(self.bdm([CF_RCREG, 0, r], 2, f"read ctrl reg 0x{r:03X}"))

    def write_creg(self, r, v):
        self.bdm([CF_WCREG, 0, r] + self._w32(v), 0, f"write ctrl reg 0x{r:03X}")

    def read_dreg(self, r):
        return self._l(self.bdm([CF_RDMREG | r], 2, f"read debug reg {r}"))

    def write_dreg(self, r, v):
        self.bdm([CF_WDMREG | r] + self._w32(v), 0, f"write debug reg {r}")

    def go(self, step=False):
        csr = self.read_dreg(0)
        csr = (csr | CSR_SSM) if step else (csr & ~CSR_SSM)
        self.write_dreg(0, csr)
        st, _ = self.call(CMD_BDM, bytes([0]) + struct.pack("<H", CF_GO), "go", allow_status=(4,))

    def read_mem(self, addr, length, size=4, chunk=4096):
        out = bytearray()
        while length > 0:
            n = min(length, chunk)
            n -= n % size
            if n == 0:
                raise ValueError("length not a multiple of access size")
            out += self.call(CMD_READ_MEM, struct.pack("<BII", size, addr, n // size),
                             f"read 0x{addr:08X}")
            addr += n
            length -= n
        return bytes(out)

    def write_mem(self, addr, data, size=4, chunk=4096):
        for off in range(0, len(data), chunk):
            part = data[off:off + chunk]
            self.call(CMD_WRITE_MEM, struct.pack("<BI", size, addr + off) + part,
                      f"write 0x{addr + off:08X}")

    def r8(self, a):  return self.read_mem(a, 1, 1)[0]
    def r16(self, a): return struct.unpack(">H", self.read_mem(a, 2, 2))[0]
    def r32(self, a): return struct.unpack(">I", self.read_mem(a, 4, 4))[0]
    def w8(self, a, v):  self.write_mem(a, bytes([v & 0xFF]), 1)
    def w16(self, a, v): self.write_mem(a, struct.pack(">H", v), 2)
    def w32(self, a, v): self.write_mem(a, struct.pack(">I", v), 4)

    # ---- EzPort
    def ez_enter(self, hz=1000000):
        return struct.unpack("<I", self.call(CMD_EZ_ENTER, struct.pack("<I", hz)))[0]

    def ez_exit(self, reset=True):
        self.call(CMD_EZ_EXIT, bytes([1 if reset else 0]))

    def ez_xfer(self, tx, nrx):
        return self.call(CMD_EZ_XFER, struct.pack("<H", nrx) + bytes(tx), "ezport")


# ---------------------------------------------------------------- helpers
def find_port():
    if serial is None:
        sys.exit("pyserial missing: pip install pyserial (inside a venv)")
    for p in serial.tools.list_ports.comports():
        if (p.vid, p.pid) == (0x2E8A, 0x000A) and "BDM" in (p.product or "BDM"):
            return p.device
    sys.exit("Pico BDM probe not found, pass --port")


def hexdump(addr, data, width=16):
    for i in range(0, len(data), width):
        row = data[i:i + width]
        asc = "".join(chr(b) if 32 <= b < 127 else "." for b in row)
        print(f"{addr + i:08X}  {row.hex(' '):<{width * 3}} {asc}")


def num(s):
    return int(s, 0)


def connect(p, do_reset=True, quiet=False):
    """Halt the CPU (via reset+BKPT by default), check the link and identify the chip."""
    if do_reset:
        p.reset(halt=True)
    else:
        p.halt()
    # Link sanity check: round-trip two patterns through D0, then restore it.
    d0 = p.read_reg(0)
    for pat in (0xA55A1234, 0x5AA5EDCB):
        p.write_reg(0, pat)
        got = p.read_reg(0)
        if got != pat:
            raise SystemExit(f"Link check failed: wrote D0=0x{pat:08X}, read 0x{got:08X}. "
                             "Try a lower --speed and check wiring.")
    p.write_reg(0, d0)
    csr = p.read_dreg(0)
    info = {"CSR": csr, "PC": p.read_creg(CREG_PC), "SR": p.read_creg(CREG_SR)}
    try:
        info["CIR"] = p.r16(CIR)
    except ProbeError as e:
        info["CIR_err"] = str(e)
    if not quiet:
        print(f"Halted: CSR=0x{csr:08X} PC=0x{info['PC']:08X} SR=0x{info['SR']:04X} "
              f"(HALT={int(bool(csr & CSR_HALT))} BKPT={int(bool(csr & CSR_BKPT))})")
        if "CIR" in info:
            cir = info["CIR"]
            print(f"CIR=0x{cir:04X}  PIN=0x{cir >> 6:03X} PRN={cir & 0x3F}"
                  + ("  (MCF5225x family)" if (cir & 0xFFC0) in (0x2340, 0x2380, 0x2400, 0x2480) else ""))
        else:
            print("Could not read CIR:", info["CIR_err"])
    return info


def setup_bars(p):
    """Make flash and SRAM visible at their usual addresses (as after a normal reset)."""
    p.write_creg(CREG_RAMBAR, RAM_BASE | 0x21)
    p.write_creg(CREG_FLASHBAR, FLASH_BASE | 0x61)


def security_report(p):
    sec = p.r32(CFMSEC)
    prot, sacc, dacc = p.r32(CFMPROT), p.r32(CFMSACC), p.r32(CFMDACC)
    secured = (sec & (1 << 30)) != 0 or (sec & 0xFFFF) == SEC_MAGIC
    keyen = (sec >> 31) & 1
    print(f"CFMSEC=0x{sec:08X} (SECSTAT={(sec >> 30) & 1}, KEYEN={keyen}, SEC=0x{sec & 0xFFFF:04X})"
          f" -> flash {'SECURED' if secured else 'not secured'}")
    print(f"CFMPROT=0x{prot:08X} CFMSACC=0x{sacc:08X} CFMDACC=0x{dacc:08X}")
    syncr, synsr, cchr = p.r16(SYNCR), p.r8(SYNSR), p.r8(CCHR)
    print(f"SYNCR=0x{syncr:04X} SYNSR=0x{synsr:02X} CCHR=0x{cchr:02X}")
    return secured


def cfm_divider(fsys_hz):
    """CFMCLKD value for a 150-200 kHz flash clock. The CFM divider input is fsys/2."""
    fin = fsys_hz / 2
    pre = 0
    if fin > 12.8e6:
        fin /= 8
        pre = 0x40
    for div in range(64):
        f = fin / (div + 1)
        if 150e3 <= f <= 200e3:
            return pre | div, f
    raise SystemExit(f"No CFMCLKD value gives 150-200 kHz for fsys={fsys_hz / 1e6:.3f} MHz")


def cfm_cmd(p, cmd, addr_offset=0, timeout=10.0):
    p.w8(CFMUSTAT, CFM_PVIOL | CFM_ACCERR)            # clear old errors
    p.w32(FLASH_BACKDOOR + addr_offset, 0xFFFFFFFF)   # latch address
    p.w8(CFMCMD, cmd)
    p.w8(CFMUSTAT, CFM_CBEIF)                         # launch
    t0 = time.time()
    while True:
        s = p.r8(CFMUSTAT)
        if s & (CFM_PVIOL | CFM_ACCERR):
            raise SystemExit(f"Flash command 0x{cmd:02X} failed, CFMUSTAT=0x{s:02X}")
        if s & CFM_CCIF:
            return s
        if time.time() - t0 > timeout:
            raise SystemExit(f"Flash command 0x{cmd:02X} timed out, CFMUSTAT=0x{s:02X}")
        time.sleep(0.01)


# ---------------------------------------------------------------- commands
def cmd_info(p, a):
    name, hz = p.info()
    print(f"{name}, BDM clock {hz} Hz")
    print("Pins:", p.pins())


def cmd_connect(p, a):
    connect(p, do_reset=not a.no_reset)
    try:
        flashbar, rambar = p.read_creg(CREG_FLASHBAR), p.read_creg(CREG_RAMBAR)
        print(f"FLASHBAR=0x{flashbar:08X} RAMBAR=0x{rambar:08X}")
    except ProbeError as e:
        print("FLASHBAR/RAMBAR read failed:", e)
    security_report(p)
    print("First flash words:")
    setup_bars(p)
    hexdump(0, p.read_mem(0, 32))


def cmd_halt(p, a):
    p.halt()
    print(f"CSR=0x{p.read_dreg(0):08X} PC=0x{p.read_creg(CREG_PC):08X}")


def cmd_go(p, a):
    p.go()
    print("Running")


def cmd_step(p, a):
    p.go(step=True)
    time.sleep(0.01)
    print(f"PC=0x{p.read_creg(CREG_PC):08X}")


def cmd_reset(p, a):
    p.reset(halt=a.halt)
    print("Reset" + (" into halt" if a.halt else ", running"))


def cmd_regs(p, a):
    for i in range(8):
        print(f"D{i}=0x{p.read_reg(i):08X}  A{i}=0x{p.read_reg(8 + i):08X}")
    print(f"SR=0x{p.read_creg(CREG_SR):04X} PC=0x{p.read_creg(CREG_PC):08X} "
          f"VBR=0x{p.read_creg(CREG_VBR):08X}")


def cmd_read(p, a):
    hexdump(a.addr, p.read_mem(a.addr, a.length, a.size))


def cmd_write(p, a):
    data = bytes.fromhex(a.hexdata)
    p.write_mem(a.addr, data, a.size)
    print(f"Wrote {len(data)} bytes")


def read_region(p, addr, length, label):
    out = bytearray()
    step = 16384
    t0 = time.time()
    for off in range(0, length, step):
        out += p.read_mem(addr + off, min(step, length - off), 4)
        pct = 100 * len(out) // length
        print(f"\r{label}: {pct:3d}% ({len(out) // 1024} KB, {time.time() - t0:.1f}s)", end="", flush=True)
    print()
    return bytes(out)


def cmd_dump(p, a):
    if not a.no_reset:
        connect(p)
        setup_bars(p)
        if security_report(p):
            print("WARNING: flash reports secured; the dump will likely be invalid.")
    first = read_region(p, a.addr, a.length, "pass 1")
    second = read_region(p, a.addr, a.length, "pass 2")
    if first != second:
        diffs = [i for i in range(len(first)) if first[i] != second[i]]
        with open(a.file + ".pass2", "wb") as f:
            f.write(second)
        with open(a.file, "wb") as f:
            f.write(first)
        raise SystemExit(f"MISMATCH between passes at {len(diffs)} bytes (first at 0x{a.addr + diffs[0]:08X}). "
                         "Lower --speed and retry. Both passes saved.")
    with open(a.file, "wb") as f:
        f.write(first)
    blank = first.count(0xFF) == len(first)
    print(f"Saved {len(first)} bytes to {a.file}, sha256 {hashlib.sha256(first).hexdigest()}")
    if blank:
        print("Note: the whole region reads as 0xFF (erased or not readable).")
    elif a.addr == 0 and len(first) >= 8:
        sp, pc = struct.unpack(">II", first[:8])
        print(f"Reset vectors: initial SP=0x{sp:08X}, initial PC=0x{pc:08X}")


def cmd_verify(p, a):
    data = open(a.file, "rb").read()
    got = read_region(p, a.addr, len(data), "verify")
    bad = sum(1 for x, y in zip(data, got) if x != y)
    print("Verify OK" if bad == 0 else f"Verify FAILED: {bad} bytes differ")
    if bad:
        sys.exit(1)


def cmd_flashinfo(p, a):
    connect(p)
    setup_bars(p)
    security_report(p)
    cfg = p.read_mem(0x400, 0x18)
    print("Flash config field @0x400:")
    hexdump(0x400, cfg)


def get_fsys(p, a):
    if a.fsys_khz:
        return a.fsys_khz * 1000
    hz = p.measure_clock()
    if hz < 1e6:
        raise SystemExit("Could not measure PSTCLK (wire MCU pin 43 to GP9) - pass --fsys-khz")
    print(f"Measured fsys = {hz / 1e6:.3f} MHz on PSTCLK")
    return hz


def cfm_prepare(p, a):
    connect(p)
    setup_bars(p)
    if security_report(p):
        raise SystemExit("Flash is secured: BDM erase/program is blocked. See README (JTAG lockout recovery).")
    fsys = get_fsys(p, a)
    clkd, fclk = cfm_divider(fsys)
    cur = p.r8(CFMCLKD)
    if cur & 0x80:
        print(f"CFMCLKD already loaded (0x{cur:02X}); it can only be written once per reset.")
        if (cur & 0x7F) != clkd:
            raise SystemExit(f"Existing CFMCLKD 0x{cur:02X} differs from wanted 0x{clkd:02X}; reset and retry.")
    else:
        p.w8(CFMCLKD, clkd)
    print(f"CFMCLKD=0x{clkd:02X} -> flash clock {fclk / 1e3:.1f} kHz")
    p.w32(CFMPROT, 0)
    p.w8(CFMUSTAT, CFM_PVIOL | CFM_ACCERR)


def cmd_erase(p, a):
    if not a.yes:
        raise SystemExit("This erases the whole flash. Make and verify a backup first, then add --yes.")
    cfm_prepare(p, a)
    print("Mass erase...")
    cfm_cmd(p, CFM_CMD_MASS_ERASE)
    s = cfm_cmd(p, CFM_CMD_BLANK)
    print("Blank check:", "OK" if s & CFM_BLANK else "NOT blank")


def cmd_program(p, a):
    if not a.yes:
        raise SystemExit("This erases and reprograms the whole flash. Make and verify a backup first, then add --yes.")
    data = bytearray(open(a.file, "rb").read())
    if len(data) > FLASH_SIZE:
        raise SystemExit("image larger than flash")
    data += b"\xFF" * (-len(data) % 4)
    if len(data) >= 0x418:
        sec = struct.unpack(">I", data[0x414:0x418])[0]
        if (sec & 0xFFFF) == SEC_MAGIC and not a.allow_secure:
            raise SystemExit("Image would SECURE the flash (CFMSEC field at 0x414). Use --allow-secure if intended.")
    cfm_prepare(p, a)
    print("Mass erase...")
    cfm_cmd(p, CFM_CMD_MASS_ERASE)
    p.set_timeout_us(200000)
    step = 4096
    t0 = time.time()
    for off in range(0, len(data), step):
        part = bytes(data[off:off + step])
        st, d = p.call(CMD_CFM_PROGRAM,
                       struct.pack("<III", FLASH_BACKDOOR + off, CFMUSTAT, CFMCMD) + part,
                       allow_status=tuple(range(1, 9)))
        if st:
            done = struct.unpack("<I", d[:4])[0] if len(d) >= 4 else 0
            raise ProbeError(st, f"program at 0x{off + 4 * done:06X} (CFMUSTAT=0x{p.r8(CFMUSTAT):02X})")
        print(f"\rprogram: {100 * (off + len(part)) // len(data):3d}% ({time.time() - t0:.1f}s)", end="", flush=True)
    print()
    got = read_region(p, 0, len(data), "verify")
    if got != bytes(data):
        bad = sum(1 for x, y in zip(data, got) if x != y)
        raise SystemExit(f"Verify FAILED: {bad} bytes differ")
    print("Programmed and verified. Run 'reset' to start the new firmware.")


def cmd_run_ram(p, a):
    data = open(a.file, "rb").read()
    data += b"\0" * (-len(data) % 4)
    if not (RAM_BASE <= a.addr and a.addr + len(data) <= RAM_BASE + RAM_SIZE):
        raise SystemExit(f"Image (0x{len(data):X} bytes at 0x{a.addr:08X}) does not fit in SRAM")
    connect(p)
    setup_bars(p)
    p.write_mem(a.addr, data)
    if p.read_mem(a.addr, len(data)) != data:
        raise SystemExit("RAM verify failed after load")
    print(f"Loaded {len(data)} bytes at 0x{a.addr:08X} (verified)")
    vbr = a.addr if a.vbr is None else a.vbr
    p.write_creg(CREG_VBR, vbr)
    sp = a.sp
    if sp is None and len(data) >= 8:
        sp = struct.unpack(">I", data[:4])[0]   # initial SP from the image's vector 0
        if not (RAM_BASE <= sp <= RAM_BASE + RAM_SIZE):
            sp = RAM_BASE + RAM_SIZE
    p.write_reg(15, sp)
    p.write_creg(CREG_SR, 0x2700)
    p.write_creg(CREG_PC, a.pc)
    print(f"VBR=0x{vbr:08X} SP=0x{sp:08X} PC=0x{a.pc:08X}")
    p.go()
    print("Running from RAM (stock flash untouched; a reset brings the stock firmware back)")


def cmd_ez_status(p, a):
    hz = p.ez_enter(a.ez_hz)
    try:
        sr = p.ez_xfer([EZ_RDSR], 1)[0]
        print(f"EzPort SPI {hz} Hz, status=0x{sr:02X}: WIP={sr & 1} WEN={(sr >> 1) & 1} "
              f"BEDIS={(sr >> 2) & 1} WEF={(sr >> 6) & 1} FS(secured)={(sr >> 7) & 1}")
        if sr in (0x00, 0xFF):
            print("Status 0x00/0xFF usually means EzPort did not respond (wiring, or board drives the QSPI pins).")
    finally:
        p.ez_exit(reset=True)


def cmd_ez_dump(p, a):
    hz = p.ez_enter(a.ez_hz)
    try:
        sr = p.ez_xfer([EZ_RDSR], 1)[0]
        print(f"EzPort SPI {hz} Hz, status=0x{sr:02X}")
        if sr & 0x80:
            raise SystemExit("EzPort reports flash secured (FS=1); READ is blocked.")
        out = bytearray()
        step = 4096
        for addr in range(a.addr, a.addr + a.length, step):
            n = min(step, a.addr + a.length - addr)
            out += p.ez_xfer([EZ_READ, (addr >> 16) & 0xFF, (addr >> 8) & 0xFF, addr & 0xFF], n)
            print(f"\rEzPort read: {100 * len(out) // a.length:3d}%", end="", flush=True)
        print()
    finally:
        p.ez_exit(reset=True)
    with open(a.file, "wb") as f:
        f.write(out)
    print(f"Saved {len(out)} bytes to {a.file}, sha256 {hashlib.sha256(out).hexdigest()}")


def cmd_clock(p, a):
    print(f"PSTCLK = {p.measure_clock() / 1e6:.3f} MHz")


def cmd_pins(p, a):
    print(p.pins(bkpt=a.bkpt, rsti=a.rsti))


def cmd_raw(p, a):
    words = [int(w, 16) for w in a.words]
    for w, r in zip(words, p.raw(words)):
        print(f"tx {w:04X} -> rx {'S' if r & 0x10000 else ' '}{r & 0xFFFF:04X}")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="serial port of the probe (auto-detected)")
    ap.add_argument("--speed", type=int, default=250000, help="BDM bit clock in Hz (default 250000, max fsys/5)")
    sub = ap.add_subparsers(dest="cmd", required=True)

    def add(name, fn, help_):
        s = sub.add_parser(name, help=help_)
        s.set_defaults(fn=fn)
        return s

    add("info", cmd_info, "probe version and pin levels")
    s = add("connect", cmd_connect, "reset+halt, check link, identify chip and flash security")
    s.add_argument("--no-reset", action="store_true", help="halt with BKPT instead of reset")
    add("halt", cmd_halt, "halt the running CPU (BKPT)")
    add("go", cmd_go, "resume execution")
    add("step", cmd_step, "single-step one instruction")
    s = add("reset", cmd_reset, "reset the target")
    s.add_argument("--halt", action="store_true", help="hold BKPT so the CPU halts at reset")
    add("regs", cmd_regs, "show core registers")
    s = add("read", cmd_read, "hexdump memory")
    s.add_argument("addr", type=num); s.add_argument("length", type=num)
    s.add_argument("--size", type=int, default=4, choices=(1, 2, 4))
    s = add("write", cmd_write, "write hex bytes to memory (RAM/registers)")
    s.add_argument("addr", type=num); s.add_argument("hexdata")
    s.add_argument("--size", type=int, default=4, choices=(1, 2, 4))
    s = add("dump", cmd_dump, "dump memory (default: whole 512 KB flash) to a file, read twice")
    s.add_argument("file"); s.add_argument("--addr", type=num, default=FLASH_BASE)
    s.add_argument("--length", type=num, default=FLASH_SIZE)
    s.add_argument("--no-reset", action="store_true", help="assume already halted")
    s = add("verify", cmd_verify, "compare memory with a file")
    s.add_argument("file"); s.add_argument("--addr", type=num, default=FLASH_BASE)
    add("flashinfo", cmd_flashinfo, "flash security/protection registers and config field")
    for name, fn, h in (("erase", cmd_erase, "mass-erase the flash (needs --yes)"),
                        ("program", cmd_program, "erase, program and verify a flash image (needs --yes)")):
        s = add(name, fn, h)
        if name == "program":
            s.add_argument("file")
            s.add_argument("--allow-secure", action="store_true")
        s.add_argument("--yes", action="store_true")
        s.add_argument("--fsys-khz", type=int, help="target system clock after reset, if PSTCLK is not wired")
    s = add("run-ram", cmd_run_ram, "reset+halt, load a binary into SRAM, set PC and run (flash untouched)")
    s.add_argument("file"); s.add_argument("--addr", type=num, default=RAM_BASE)
    s.add_argument("--pc", type=num, default=RAM_BASE + 0x400)
    s.add_argument("--sp", type=num, help="initial A7 (default: vector 0 of the image)")
    s.add_argument("--vbr", type=num, help="vector base (default: --addr)")
    s = add("ez-status", cmd_ez_status, "read EzPort status (security bit) - resets the target")
    s.add_argument("--ez-hz", type=int, default=500000)
    s = add("ez-dump", cmd_ez_dump, "dump flash through EzPort instead of BDM")
    s.add_argument("file"); s.add_argument("--addr", type=num, default=0)
    s.add_argument("--length", type=num, default=FLASH_SIZE)
    s.add_argument("--ez-hz", type=int, default=500000)
    add("clock", cmd_clock, "measure target clock on PSTCLK (GP9)")
    s = add("pins", cmd_pins, "read pins, optionally drive BKPT/RSTI")
    s.add_argument("--bkpt", type=int, choices=(0, 1)); s.add_argument("--rsti", type=int, choices=(0, 1))
    s = add("raw", cmd_raw, "send raw 17-bit packets (hex words), show responses")
    s.add_argument("words", nargs="+")

    a = ap.parse_args(argv)
    p = Probe(a.port or find_port())
    try:
        actual = p.set_speed(a.speed)
        if abs(actual - a.speed) > a.speed * 0.05:
            print(f"BDM clock {actual} Hz")
        a.fn(p, a)
    except ProbeError as e:
        sys.exit(f"Error: {e}")
    finally:
        p.close()


if __name__ == "__main__":
    main()
