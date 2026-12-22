#!/usr/bin/env python3
"""Host tool for the Pico ColdFire V1 BDM probe (MCF51CN128, Innbox F28).

Single-wire BKGD debug. Examples:
    python cfv1bdm.py info                 # probe version, BKGD/RESET levels
    python cfv1bdm.py connect              # reset into halt, SYNC, chip ID, security
    python cfv1bdm.py dump f28-stock.bin   # read the 128 KB flash twice and compare
    python cfv1bdm.py flash kojot-f28-flash.bin   # erase + program + verify, then run
    python cfv1bdm.py dump f28-ram.bin --ram
    python cfv1bdm.py regs
    python cfv1bdm.py read 0xFF8100 16 --size 1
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
CMD_INFO, CMD_SET_PINS, CMD_PINS, CMD_RESET = 0x01, 0x02, 0x03, 0x04
CMD_SYNC, CMD_SET_BDC, CMD_SET_ACK, CMD_HOLD_BKGD = 0x05, 0x06, 0x07, 0x08
CMD_BDM, CMD_READ_MEM, CMD_WRITE_MEM = 0x10, 0x11, 0x12

ST_NO_ACK = 2
STATUS_TEXT = {
    1: "no SYNC answer from the target (check BKGD wiring, GND, power; is BKGD on the right Pico pin?)",
    2: "target did not ACK the command (running in stop mode, secured, or a timing problem)",
    3: "BDC clock unknown, SYNC first",
    4: "RESET line stays low (something holds it, or the RESET wire is on the wrong pin)",
    5: "bad parameters",
    6: "unknown probe command (wrong probe firmware? this tool needs pico_cfv1bdm.uf2)",
    7: "refused: this XCSR write would mass-erase the flash",
}

RESET_RUN, RESET_HALT, SOFT_HALT, SOFT_RUN = 0, 1, 2, 3
CMDF_ACK, CMDF_HOLD_LOW = 0x01, 0x02

# ColdFire V1 BDM commands
V1_ACK_ENABLE, V1_ACK_DISABLE, V1_BACKGROUND, V1_GO = 0x02, 0x03, 0x04, 0x08
V1_READ_XCSR, V1_READ_CSR2, V1_READ_CSR3 = 0x2D, 0x2E, 0x2F
V1_WRITE_XCSR, V1_WRITE_CSR2, V1_WRITE_CSR3 = 0x0D, 0x0E, 0x0F
V1_READ_RN, V1_WRITE_RN = 0x60, 0x40
V1_READ_CREG, V1_WRITE_CREG = 0xE0, 0xC0
V1_READ_DREG, V1_WRITE_DREG = 0xA0, 0x80

XCSR_HALT, XCSR_STOP, XCSR_CLKSW, XCSR_SEC, XCSR_ENBDM = 0x80, 0x40, 0x04, 0x02, 0x01
XCSR_ERASE = 0x02   # same bit as SEC: reads as 'secured', writing 1 starts a mass erase
CSR_SSM = 1 << 4

CREG_OTHER_A7, CREG_VBR, CREG_CPUCR, CREG_SR, CREG_PC = 0, 1, 2, 14, 15

# MCF51CN128 memory map (24-bit addresses)
FLASH_BASE, FLASH_SIZE = 0x000000, 128 * 1024
RAM_BASE, RAM_SIZE = 0x800000, 24 * 1024
SRS = 0xFF8100      # system reset status
SDID = 0xFF8106     # SDIDH:SDIDL, expected id 0xC2F (upper nibble = revision)
SDID_MCF51CN128 = 0xC2F
SOPT1 = 0xFF8101

# flash controller (FTSR)
FCDIV, FSTAT = 0xFF82E0, 0xFF82E5
FCDIV_FDIVLD, FCDIV_PRDIV8 = 0x80, 0x40
SECTOR = 0x400
UNIT_START, UNIT_END = 0x3E0, 0x400     # MAC (0x3E0) + versions + oscillator trim (0x3FE/0x3FF)
NVOPT = 0x40F

# Flash command loop, run from RAM at 0x800000 (source: FLASH_STUB_SRC below,
# assembled with m68k-linux-gnu-as -mcpu=51cn).
# In: a0 = source words, a1 = flash address, d1 = count, d3 = command
# (0x20 program, 0x40 sector erase), d4 = address step.
# Out: halts with d0 = 0 (ok) or 1 (error at a1), d2 = last FSTAT.
FLASH_STUB = bytes.fromhex(
    "7a5511c581002a3c000000aa11c581007a3011c582e52018228011c382e62a3c"
    "0000008011c582e54e71143882e50802000667f67030c082660ad3c4538166c0"
    "70004ac870014ac8")
FLASH_STUB_SRC = """
loop:   moveq   #0x55,%d5 ; move.b %d5,0xFFFF8100      | kick the COP
        move.l  #0xAA,%d5 ; move.b %d5,0xFFFF8100
        moveq   #0x30,%d5 ; move.b %d5,0xFFFF82E5      | clear FPVIOL/FACCERR
        move.l  (%a0)+,%d0 ; move.l %d0,(%a1)          | latch address + data
        move.b  %d3,0xFFFF82E6                         | FCMD
        move.l  #0x80,%d5 ; move.b %d5,0xFFFF82E5      | launch
        nop
wait:   move.b  0xFFFF82E5,%d2 ; btst #6,%d2 ; beq.s wait
        moveq   #0x30,%d0 ; and.l %d2,%d0 ; bne.s err
        add.l   %d4,%a1 ; subq.l #1,%d1 ; bne.s loop
        moveq   #0,%d0 ; halt
err:    moveq   #1,%d0 ; halt
"""
STUB_AT, BUF_AT, BUF_SIZE = 0x800000, 0x800100, 0x4000


class ProbeError(Exception):
    def __init__(self, status, what=""):
        self.status = status
        super().__init__(f"{what}: {STATUS_TEXT.get(status, f'status {status}')}")


class Probe:
    def __init__(self, port, timeout=10.0):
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
        hz, bkgd, rst, ack = struct.unpack("<IBBB", rest[:7])
        return {"version": name.decode(), "bdc_hz": hz, "pin_bkgd": bkgd, "pin_reset": rst, "ack": ack}

    def set_pins(self, bkgd, reset):
        self.call(CMD_SET_PINS, bytes([bkgd, reset]), "set pins")

    def pins(self, bkgd_low=None, reset_low=None):
        mask = (1 if bkgd_low is not None else 0) | (2 if reset_low is not None else 0)
        val = (1 if bkgd_low else 0) | (2 if reset_low else 0)
        s = struct.unpack("<I", self.call(CMD_PINS, bytes([mask, val])))[0]
        return {"BKGD": s & 1, "RESET": (s >> 1) & 1}

    def reset(self, mode, hold_ms=20):
        self.call(CMD_RESET, struct.pack("<BH", mode, hold_ms), "reset")

    def hold_bkgd(self, ms):
        self.call(CMD_HOLD_BKGD, struct.pack("<I", ms), "hold BKGD")

    def sync(self, low_us=1000):
        d = self.call(CMD_SYNC, struct.pack("<I", low_us), "SYNC")
        return struct.unpack("<II", d)

    def set_bdc(self, hz):
        self.call(CMD_SET_BDC, struct.pack("<I", hz))

    def set_ack(self, on, timeout_us=5000):
        self.call(CMD_SET_ACK, struct.pack("<BI", 1 if on else 0, timeout_us))

    def bdm(self, tx, nrx=0, flags=CMDF_ACK, what="BDM command", allow_status=()):
        return self.call(CMD_BDM, bytes([flags, nrx]) + bytes(tx), what, allow_status)

    # ---- target level
    def enable_ack(self):
        """Turn on ACK handshaking; falls back to fixed delays if the target won't ACK."""
        self.set_ack(True)
        st, _ = self.bdm([V1_ACK_ENABLE], 0, CMDF_ACK, "ACK_ENABLE", allow_status=(ST_NO_ACK,))
        if st:
            self.set_ack(False)
        return st == 0

    def xcsr(self):
        return self.bdm([V1_READ_XCSR], 1, 0, "READ_XCSR")[0]

    def csr2(self):
        return self.bdm([V1_READ_CSR2], 1, 0, "READ_CSR2")[0]

    def csr3(self):
        return self.bdm([V1_READ_CSR3], 1, 0, "READ_CSR3")[0]

    def write_xcsr(self, v):
        if v & XCSR_ERASE:
            raise ValueError("refusing XCSR write with the ERASE bit")
        self.bdm([V1_WRITE_XCSR, v & 0xFF], 0, 0, "WRITE_XCSR")

    def background(self):
        self.bdm([V1_BACKGROUND], 0, CMDF_ACK, "BACKGROUND")

    def go(self):
        self.bdm([V1_GO], 0, CMDF_ACK, "GO")

    @staticmethod
    def _l(d):
        return struct.unpack(">I", d)[0]

    def read_reg(self, n):          # 0-7 D0-D7, 8-15 A0-A7
        return self._l(self.bdm([V1_READ_RN | n], 4))

    def write_reg(self, n, v):
        self.bdm([V1_WRITE_RN | n] + list(struct.pack(">I", v)))

    def read_creg(self, r):
        return self._l(self.bdm([V1_READ_CREG | r], 4))

    def write_creg(self, r, v):
        self.bdm([V1_WRITE_CREG | r] + list(struct.pack(">I", v)))

    def read_dreg(self, r):
        return self._l(self.bdm([V1_READ_DREG | r], 4))

    def write_dreg(self, r, v):
        self.bdm([V1_WRITE_DREG | r] + list(struct.pack(">I", v)))

    def read_mem(self, addr, length, size=4, chunk=4096):
        if length % size:
            raise ValueError("length must be a multiple of size")
        out = bytearray()
        while len(out) < length:
            n = min(chunk, length - len(out))
            a = (addr + len(out)) & 0xFFFFFF
            out += self.call(CMD_READ_MEM, struct.pack("<BII", size, a, n // size), "read memory")
        return bytes(out)

    def write_mem(self, addr, data, size=4, chunk=4096):
        for off in range(0, len(data), chunk):
            part = data[off:off + chunk]
            self.call(CMD_WRITE_MEM, struct.pack("<BI", size, (addr + off) & 0xFFFFFF) + part, "write memory")

    def r8(self, a):  return self.read_mem(a, 1, 1)[0]
    def r16(self, a): return struct.unpack(">H", self.read_mem(a, 2, 2))[0]
    def r32(self, a): return struct.unpack(">I", self.read_mem(a, 4, 4))[0]
    def w8(self, a, v):  self.write_mem(a, bytes([v & 0xFF]), 1)
    def w16(self, a, v): self.write_mem(a, struct.pack(">H", v), 2)
    def w32(self, a, v): self.write_mem(a, struct.pack(">I", v), 4)


def find_port():
    if serial is None:
        sys.exit("pyserial missing: pip install pyserial (inside a venv)")
    for p in serial.tools.list_ports.comports():
        if (p.vid, p.pid) == (0x2E8A, 0x000A) and "V1" in (p.product or "V1"):
            return p.device
    sys.exit("Pico ColdFire V1 BDM probe not found, pass --port")


def hexdump(addr, data, width=16):
    for i in range(0, len(data), width):
        row = data[i:i + width]
        asc = "".join(chr(b) if 32 <= b < 127 else "." for b in row)
        print(f"{addr + i:06X}  {row.hex(' '):<{width * 3}} {asc}")


def num(s):
    return int(s, 0)


def xcsr_text(x):
    state = "HALTED" if x & XCSR_HALT else "STOPPED" if x & XCSR_STOP else "running"
    return (f"XCSR=0x{x:02X} ({state}, ENBDM={x & XCSR_ENBDM}, CLKSW={int(bool(x & XCSR_CLKSW))}, "
            f"SECURED={int(bool(x & XCSR_SEC))})")


def stable_sync(p, a, tries=8):
    """SYNC until two readings in a row agree within 2 %. Right after a reset or a
    clock switch the first answer can be off by 20 %, which garbles every later bit."""
    last = None
    for _ in range(tries):
        hz, _ = p.sync(a.sync_us)
        if last and abs(hz - last) <= 0.02 * last:
            hz = (hz + last) // 2
            p.set_bdc(hz)
            return hz
        last = hz
        time.sleep(0.005)
    return last          # never settled: keep the last reading, the link check decides


def do_sync(p, a, quiet=False):
    if a.bdc_hz:
        p.set_bdc(a.bdc_hz)
        hz = a.bdc_hz
    else:
        try:
            hz = stable_sync(p, a)
        except ProbeError:
            lv = p.pins()
            hint = ("BKGD reads LOW: wrong pin, board unpowered, or BKGD shorted" if not lv["BKGD"]
                    else "BKGD idles high but nobody answers: wrong pin, missing GND, or BDM disabled "
                         "by the firmware (try connect --por)")
            raise SystemExit(f"SYNC failed. {hint}.")
    if not quiet:
        print(f"SYNC: target BDC clock {hz / 1e6:.3f} MHz")
    return hz


def link_ok(p):
    """Write/read patterns through D0. False on any mismatch or missing ACK."""
    try:
        d0 = p.read_reg(0)
        for pat in (0xA55A1234, 0x5AA5EDCB):
            p.write_reg(0, pat)
            if p.read_reg(0) != pat:
                return False
        p.write_reg(0, d0)
        return True
    except ProbeError:
        return False


def resync(p, a, quiet=True, tries=4):
    """Measure the BDC clock until the D0 link check passes."""
    for i in range(tries):
        if i:
            time.sleep(0.02)
        hz = do_sync(p, a, quiet=True)
        if link_ok(p):
            if not quiet:
                print(f"SYNC: target BDC clock {hz / 1e6:.3f} MHz")
            return hz
    raise SystemExit(f"Link check failed {tries} times (last BDC clock {hz / 1e6:.3f} MHz). "
                     "Check GND and the BKGD wire length, then try again.")


def connect(p, a, quiet=False):
    """Reset into halt, measure BDC clock, enable ACK, make sure the core is halted."""
    if a.por:
        print(f"Holding BKGD low for {a.por} s: switch the board OFF and back ON now ...", flush=True)
        p.hold_bkgd(int(a.por * 1000))
    elif a.soft:
        do_sync(p, a, quiet=True)
        p.reset(SOFT_HALT)
    elif not a.no_reset:
        p.reset(RESET_HALT)
    do_sync(p, a, quiet)
    ack = p.enable_ack()
    x = p.xcsr()
    if x == 0xFF:
        raise SystemExit("XCSR reads 0xFF: BKGD probably not the BDM pin, or the link timing is off.")
    if not x & XCSR_ENBDM:
        p.write_xcsr((x & XCSR_CLKSW) | XCSR_ENBDM)
        x = p.xcsr()
        if not x & XCSR_ENBDM:
            raise SystemExit("Could not enable BDM (XCSR.ENBDM stays 0).")
    if not x & XCSR_HALT:
        p.background()
        time.sleep(0.01)
        x = p.xcsr()
    if not quiet:
        print(xcsr_text(x) + f", ACK {'on' if ack else 'off (fixed delays)'}")
    if not x & XCSR_HALT:
        raise SystemExit("Core did not halt.")
    if x & XCSR_SEC:
        print("WARNING: device is SECURED. Memory reads return nothing useful; the only way in is a "
              "mass erase, which destroys the stock firmware. Not done automatically.")
        return x
    if not link_ok(p):
        if not quiet:
            print("Link check failed, measuring the BDC clock again ...")
        resync(p, a, quiet)
    sdid = p.r16(SDID)
    srs = p.r8(SRS)
    if not quiet:
        ok = (sdid & 0x0FFF) == SDID_MCF51CN128
        print(f"SDID=0x{sdid:04X} ({'MCF51CN128' if ok else 'unexpected, expected 0x?C2F'}, "
              f"rev {sdid >> 12}), SRS=0x{srs:02X}")
        print(f"PC=0x{p.read_creg(CREG_PC):08X} SR=0x{p.read_creg(CREG_SR):04X}")
        print("Link check OK")
    return x


# ---------------------------------------------------------------- commands
def cmd_info(p, a):
    i = p.info()
    clk = f"{i['bdc_hz'] / 1e6:.3f} MHz" if i["bdc_hz"] else "unknown (not synced yet)"
    print(f"{i['version']}  BKGD=GP{i['pin_bkgd']} RESET=GP{i['pin_reset']}  BDC clock {clk}")
    lv = p.pins()
    print(f"Pin levels: BKGD={lv['BKGD']} RESET={lv['RESET']}  (both should be 1 with the board powered)")


def cmd_sync(p, a):
    do_sync(p, a)
    print(xcsr_text(p.xcsr()))


def cmd_connect(p, a):
    connect(p, a)


def cmd_status(p, a):
    do_sync(p, a, quiet=True)
    print(xcsr_text(p.xcsr()))
    print(f"CSR2=0x{p.csr2():02X} CSR3=0x{p.csr3():02X}")


def cmd_halt(p, a):
    do_sync(p, a, quiet=True)
    p.enable_ack()
    p.background()
    time.sleep(0.01)
    print(xcsr_text(p.xcsr()))


def cmd_go(p, a):
    p.go()
    print("Running")


def cmd_reset(p, a):
    if a.soft:
        do_sync(p, a, quiet=True)
        p.reset(SOFT_HALT if a.halt else SOFT_RUN)
    else:
        p.reset(RESET_HALT if a.halt else RESET_RUN)
    print("Reset" + (" into halt" if a.halt else ""))


def cmd_regs(p, a):
    for row in range(2):
        print("  ".join(f"{'DA'[row]}{i}={p.read_reg(row * 8 + i):08X}" for i in range(8)))
    print(f"PC={p.read_creg(CREG_PC):08X} SR={p.read_creg(CREG_SR):04X} "
          f"VBR={p.read_creg(CREG_VBR):08X} CPUCR={p.read_creg(CREG_CPUCR):08X} "
          f"OTHER_A7={p.read_creg(CREG_OTHER_A7):08X}")


def cmd_read(p, a):
    hexdump(a.addr, p.read_mem(a.addr, a.length, a.size))


def cmd_write(p, a):
    data = bytes.fromhex(a.hexdata)
    p.write_mem(a.addr, data, a.size)
    print(f"Wrote {len(data)} bytes at 0x{a.addr:06X}")


def read_region(p, addr, length, label):
    out = bytearray()
    step = 4096
    t0 = time.time()
    for off in range(0, length, step):
        out += p.read_mem(addr + off, min(step, length - off), 4)
        pct = 100 * len(out) // length
        print(f"\r{label}: {pct:3d}% ({len(out) // 1024} KB, {time.time() - t0:.1f}s)", end="", flush=True)
    print()
    return bytes(out)


def cmd_dump(p, a):
    if a.ram:
        a.addr, a.length = RAM_BASE, RAM_SIZE
    if not a.no_reset:
        x = connect(p, a)
        if x & XCSR_SEC:
            raise SystemExit("Device secured, not dumping.")
    first = read_region(p, a.addr, a.length, "pass 1")
    second = read_region(p, a.addr, a.length, "pass 2")
    if first != second and not a.ram:
        diffs = [i for i in range(len(first)) if first[i] != second[i]]
        with open(a.file + ".pass2", "wb") as f:
            f.write(second)
        with open(a.file, "wb") as f:
            f.write(first)
        raise SystemExit(f"MISMATCH between passes at {len(diffs)} bytes (first at 0x{a.addr + diffs[0]:06X}). "
                         "Both passes saved. Retry; if it persists, shorten the wires / add a 4.7k pull-up "
                         "from BKGD to the board's 3.3 V.")
    with open(a.file, "wb") as f:
        f.write(first)
    print(f"Saved {len(first)} bytes to {a.file}, sha256 {hashlib.sha256(first).hexdigest()}")
    if first.count(0xFF) == len(first):
        print("Note: the whole region reads as 0xFF (erased?).")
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


def cmd_run_ram(p, a):
    data = open(a.file, "rb").read()
    data += b"\0" * (-len(data) % 4)
    if not (RAM_BASE <= a.addr and a.addr + len(data) <= RAM_BASE + RAM_SIZE):
        raise SystemExit(f"Image (0x{len(data):X} bytes at 0x{a.addr:06X}) does not fit in the 24 KB RAM")
    connect(p, a)
    p.write_mem(a.addr, data)
    if p.read_mem(a.addr, len(data)) != data:
        raise SystemExit("RAM verify failed after load")
    print(f"Loaded {len(data)} bytes at 0x{a.addr:06X} (verified)")
    vbr = a.addr if a.vbr is None else a.vbr
    p.write_creg(CREG_VBR, vbr)
    sp = a.sp
    if sp is None:
        sp = struct.unpack(">I", data[:4])[0]
        if not (RAM_BASE <= sp <= RAM_BASE + RAM_SIZE):
            sp = RAM_BASE + RAM_SIZE
    p.write_reg(15, sp)
    p.write_creg(CREG_SR, 0x2700)
    p.write_creg(CREG_PC, a.pc)
    print(f"VBR=0x{vbr:08X} SP=0x{sp:08X} PC=0x{a.pc:08X}")
    p.go()
    print("Running from RAM (flash untouched; a reset brings the stock firmware back)")


def fcdiv_for(bus_hz):
    """FCDIV value that brings the flash clock into 150-200 kHz, nearest 175 kHz."""
    best = None
    for prdiv8 in (0, 1):
        fin = bus_hz / (8 if prdiv8 else 1)
        for div in range(64):
            f = fin / (div + 1)
            if 150e3 <= f <= 200e3 and (best is None or abs(f - 175e3) < abs(best[1] - 175e3)):
                best = ((FCDIV_PRDIV8 if prdiv8 else 0) | div, f)
    if best is None:
        raise SystemExit(f"No flash clock divider fits a {bus_hz / 1e6:.2f} MHz bus clock")
    return best


def run_stub(p, cmd, addr, count, step, timeout):
    p.write_reg(8, BUF_AT)          # a0
    p.write_reg(9, addr)            # a1
    p.write_reg(1, count)           # d1
    p.write_reg(3, cmd)             # d3
    p.write_reg(4, step)            # d4
    p.write_creg(CREG_SR, 0x2700)
    p.write_creg(CREG_PC, STUB_AT)
    p.go()
    t0 = time.time()
    while not p.xcsr() & XCSR_HALT:
        if time.time() - t0 > timeout:
            raise SystemExit(f"Flash routine did not finish within {timeout} s (command 0x{cmd:02X} at "
                             f"0x{addr:05X}). The chip may have reset; nothing is lost, run flash again.")
        time.sleep(0.005)
    d0, d2, a1 = p.read_reg(0), p.read_reg(2), p.read_reg(9)
    if d0 != 0:
        raise SystemExit(f"Flash command 0x{cmd:02X} failed at 0x{a1:05X} (FSTAT=0x{d2 & 0xFF:02X}"
                         f"{', protection violation' if d2 & 0x20 else ''}{', access error' if d2 & 0x10 else ''})")


def cmd_flash(p, a):
    img = bytearray(open(a.file, "rb").read())
    img += b"\xff" * (-len(img) % 4)
    if len(img) > FLASH_SIZE:
        raise SystemExit(f"{a.file} is {len(img)} bytes, larger than the 128 KB flash")
    if len(img) < 8 or img[0:4] == b"\xff" * 4:
        raise SystemExit("Image has no reset vectors at 0: not a full flash image (use kojot-f28-flash.bin)")
    if len(img) > NVOPT and img[NVOPT] & 3 == 2:
        raise SystemExit("Image would SECURE the chip (NVOPT at 0x40F), refusing")

    x = connect(p, a)
    if x & XCSR_SEC:
        raise SystemExit("Device secured: flashing would need a mass erase first, not done automatically.")

    # per-unit data: keep the chip's MAC/trim unless the image brings its own
    chip_unit = p.read_mem(UNIT_START, UNIT_END - UNIT_START)
    mac_ok = lambda m: m not in (b"\xff" * 6, b"\0" * 6) and not m[0] & 1
    fmt = lambda m: ":".join(f"{b:02x}" for b in m)
    if len(img) < UNIT_END:
        img += b"\xff" * (UNIT_END - len(img))
    if img[UNIT_START:UNIT_END] == b"\xff" * (UNIT_END - UNIT_START):
        if mac_ok(chip_unit[:6]):
            img[UNIT_START:UNIT_END] = chip_unit
            print(f"Keeping this unit's MAC {fmt(chip_unit[:6])} and trim from 0x3E0-0x3FF")
        elif not a.force:
            raise SystemExit("Neither the chip nor the image has a MAC at 0x3E0. Add it with "
                             "tools/put-unit-data.py from this unit's backup, or pass --force.")
    else:
        if mac_ok(chip_unit[:6]) and chip_unit[:6] != img[UNIT_START:UNIT_START + 6]:
            print(f"NOTE: image MAC {fmt(img[UNIT_START:UNIT_START + 6])} replaces the chip's "
                  f"{fmt(chip_unit[:6])}")

    # BDC clock = bus clock while CLKSW is set: measure the bus that way, then go back
    # to the slower alternate clock (CLKSW=0, ~8 MHz) for the transfers, which the
    # Pico handles more reliably than 24 MHz.
    x = p.xcsr()
    if not x & XCSR_CLKSW:
        p.write_xcsr(XCSR_CLKSW | XCSR_ENBDM)
    time.sleep(0.01)
    hz = stable_sync(p, a)
    fcdiv, fclk = fcdiv_for(hz)
    p.write_xcsr(XCSR_ENBDM)
    time.sleep(0.01)
    resync(p, a)
    cur = p.r8(FCDIV)
    if cur & FCDIV_FDIVLD:
        print(f"FCDIV already set since reset (0x{cur:02X}); using it")
    else:
        p.w8(FCDIV, fcdiv)
        print(f"Bus clock {hz / 1e6:.2f} MHz, flash clock {fclk / 1e3:.0f} kHz (FCDIV=0x{fcdiv:02X})")

    p.write_mem(STUB_AT, FLASH_STUB + b"\0" * (-len(FLASH_STUB) % 4))
    if p.read_mem(STUB_AT, len(FLASH_STUB) + (-len(FLASH_STUB) % 4))[:len(FLASH_STUB)] != FLASH_STUB:
        raise SystemExit("RAM check failed while loading the flash routine")

    t0 = time.time()
    nsec = FLASH_SIZE // SECTOR
    p.write_mem(BUF_AT, b"\xff" * 4 * nsec)
    print(f"Erasing all {nsec} sectors ...", flush=True)
    run_stub(p, 0x40, 0, nsec, SECTOR, timeout=30)

    total = sum(1 for off in range(0, len(img), BUF_SIZE) if img[off:off + BUF_SIZE].strip(b"\xff"))
    done = 0
    for off in range(0, len(img), BUF_SIZE):
        part = bytes(img[off:off + BUF_SIZE])
        if not part.strip(b"\xff"):
            continue
        p.write_mem(BUF_AT, part)
        run_stub(p, 0x20, off, len(part) // 4, 4, timeout=30)
        done += 1
        print(f"\rProgramming: {100 * done // total:3d}%", end="", flush=True)
    print(f"\rProgrammed {len(img)} bytes in {time.time() - t0:.1f} s")

    got = read_region(p, 0, len(img), "verify")
    bad = [i for i in range(len(img)) if img[i] != got[i]]
    if bad:
        raise SystemExit(f"Verify FAILED: {len(bad)} bytes differ, first at 0x{bad[0]:05X}")
    print("Verify OK")
    if a.no_run:
        print("Left halted (--no-run)")
    else:
        p.reset(RESET_RUN)
        print("Reset: the new firmware is starting (console on edge fingers B9/T9, 115200 8N1)")


def cmd_pins(p, a):
    lv = p.pins(None if a.bkgd is None else a.bkgd == 0, None if a.reset is None else a.reset == 0)
    print(f"BKGD={lv['BKGD']} RESET={lv['RESET']}")


def cmd_raw(p, a):
    tx = bytes.fromhex("".join(a.bytes))
    flags = (CMDF_ACK if a.ack else 0)
    print(p.bdm(tx, a.rx, flags, "raw").hex(" ") or "(ok)")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="serial port of the probe (auto-detected)")
    ap.add_argument("--bkgd-pin", type=int, default=5, help="Pico GPIO wired to BKGD (default GP5 = finger B2)")
    ap.add_argument("--reset-pin", type=int, default=6, help="Pico GPIO wired to RESET (default GP6 = finger T2)")
    ap.add_argument("--bdc-hz", type=int, help="skip SYNC and use this BDC clock")
    ap.add_argument("--sync-us", type=int, default=1000, help="SYNC request low time in us (default 1000)")
    sub = ap.add_subparsers(dest="cmd", required=True)

    def add(name, fn, help_, halting=False):
        s = sub.add_parser(name, help=help_)
        s.set_defaults(fn=fn, por=None, soft=False, no_reset=False)
        if halting:
            g = s.add_mutually_exclusive_group()
            g.add_argument("--soft", action="store_true", help="reset via BDM (CSR2.BDFR) instead of the RESET pin")
            g.add_argument("--por", type=float, metavar="SEC",
                           help="hold BKGD low SEC seconds while you power-cycle the board (no RESET wire needed, "
                                "works even if the firmware disabled BKGD)")
            g.add_argument("--no-reset", action="store_true", help="don't reset, just halt the running core")
        return s

    add("info", cmd_info, "probe version and pin levels")
    add("sync", cmd_sync, "measure the target BDC clock (non-intrusive)")
    add("connect", cmd_connect, "reset into halt, identify chip, check security and link", True)
    add("status", cmd_status, "show XCSR/CSR2/CSR3 (non-intrusive)")
    add("halt", cmd_halt, "halt the running core")
    add("go", cmd_go, "resume execution")
    s = add("reset", cmd_reset, "reset the target")
    s.add_argument("--halt", action="store_true", help="halt at reset (BKGD held low)")
    s.add_argument("--soft", action="store_true", help="via BDM CSR2.BDFR instead of the RESET pin")
    add("regs", cmd_regs, "show core registers (core must be halted)")
    s = add("read", cmd_read, "hexdump memory")
    s.add_argument("addr", type=num); s.add_argument("length", type=num)
    s.add_argument("--size", type=int, default=4, choices=(1, 2, 4))
    s = add("write", cmd_write, "write hex bytes to memory (RAM/registers)")
    s.add_argument("addr", type=num); s.add_argument("hexdata")
    s.add_argument("--size", type=int, default=4, choices=(1, 2, 4))
    s = add("dump", cmd_dump, "dump memory (default: the whole 128 KB flash) to a file, read twice", True)
    s.add_argument("file"); s.add_argument("--addr", type=num, default=FLASH_BASE)
    s.add_argument("--length", type=num, default=FLASH_SIZE)
    s.add_argument("--ram", action="store_true", help="dump the 24 KB RAM instead")
    s = add("verify", cmd_verify, "compare memory with a file")
    s.add_argument("file"); s.add_argument("--addr", type=num, default=FLASH_BASE)
    s = add("run-ram", cmd_run_ram, "reset+halt, load a binary into RAM, set PC and run (flash untouched)", True)
    s.add_argument("file"); s.add_argument("--addr", type=num, default=RAM_BASE)
    s.add_argument("--pc", type=num, default=RAM_BASE + 0x400)
    s.add_argument("--sp", type=num, help="initial A7 (default: vector 0 of the image)")
    s.add_argument("--vbr", type=num, help="vector base (default: --addr)")
    s = add("flash", cmd_flash, "erase the whole flash, program a full image, verify, run", True)
    s.add_argument("file")
    s.add_argument("--no-run", action="store_true", help="stay halted after programming")
    s.add_argument("--force", action="store_true", help="program even without a MAC at 0x3E0")
    s = add("pins", cmd_pins, "read pins, optionally drive BKGD/RESET (0 = low, 1 = release)")
    s.add_argument("--bkgd", type=int, choices=(0, 1)); s.add_argument("--reset", type=int, choices=(0, 1))
    s = add("raw", cmd_raw, "send raw BDM bytes (hex), optionally wait for ACK and read bytes back")
    s.add_argument("bytes", nargs="+"); s.add_argument("--rx", type=int, default=0)
    s.add_argument("--ack", action="store_true")

    a = ap.parse_args(argv)
    p = Probe(a.port or find_port())
    try:
        i = p.info()
        if not i["version"].startswith("PICO-CFV1BDM"):
            raise SystemExit(f"Probe runs '{i['version']}', flash pico_cfv1bdm.uf2 for the F28.")
        if (i["pin_bkgd"], i["pin_reset"]) != (a.bkgd_pin, a.reset_pin):
            p.set_pins(a.bkgd_pin, a.reset_pin)
        a.fn(p, a)
    except ProbeError as e:
        sys.exit(f"Error: {e}")
    finally:
        p.close()


if __name__ == "__main__":
    main()
