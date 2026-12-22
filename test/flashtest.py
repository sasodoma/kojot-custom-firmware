#!/usr/bin/env python3
"""Runs tools/kojot-flash.py against a simulated stock switch, then against
the real Kojot network code (tapserver), in throwaway network namespaces.

    make -C test tapserver
    sudo python3 test/flashtest.py build/f28/kojot-f28-<ver>.img build/f29/kojot-f29-<ver>.img

The simulated switch does what was read out of the stock firmware: SNMP
agent, upgrade status codes, TFTP client, DHCP client. It is not the stock
code itself. Linux, root, Python standard library only.
"""
import itertools
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "..", "tools", "kojot-flash.py")
MAC = "00:d0:50:43:cd:51"               # the one tapserver uses
MIB = "1.3.6.1.4.1.1332.1.1.6"
MODELS = {"f28": ("InnboxF28", "2.1.2-0.1", MIB + ".4.4"),
          "f29": ("InnboxF29", "2.2.1b1-0.1", MIB + ".6.4")}


def sh(cmd, check=True):
    return subprocess.run(cmd, shell=True, check=check, stdout=subprocess.PIPE,
                          stderr=None if check else subprocess.DEVNULL)


# ------------------------------------------------- the simulated stock switch
# (a separate process: flashtest.py --stock <model> <options> <result file>)

def ber(data):
    out, p = [], 0
    while p < len(data):
        tag, n = data[p], data[p + 1]
        p += 2
        if n > 127:
            k = n & 127
            n = int.from_bytes(data[p:p + k], "big")
            p += k
        out.append((tag, data[p:p + n]))
        p += n
    return out


def enc(tag, body):
    return bytes([tag]) + (bytes([len(body)]) if len(body) < 128 else bytes([0x81, len(body)])) + body


def oid_text(b):
    out, v = [b[0] // 40, b[0] % 40], 0
    for x in b[1:]:
        v = v << 7 | x & 127
        if x < 128:
            out.append(v)
            v = 0
    return ".".join(map(str, out))


class Stock:
    def __init__(self, model, opts, result):
        product, version, up = MODELS[model]
        self.up, self.opts, self.result = up, opts, result
        self.values = {MIB + ".1.1.0": product, MIB + ".2.5.0": MAC.replace(":", ""),
                       MIB + ".1.2.0": "9.9" if "otherversion" in opts else version,
                       up + ".1.0": "", up + ".2.0": 16 if "stale" in opts else 1}
        self.start = False

    def dhcp(self):
        # Ubuntu's reverse path filter drops every answer while the interface
        # has no address yet; a switch has no such filter
        for conf in ("all", "kjsw0"):
            with open("/proc/sys/net/ipv4/conf/%s/rp_filter" % conf, "w") as f:
                f.write("0")
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        s.setsockopt(socket.SOL_SOCKET, 25, b"kjsw0\0")
        s.bind(("", 68))
        s.settimeout(2)
        hw = bytes.fromhex(MAC.replace(":", ""))

        def msg(kind, extra=b""):
            return (b"\1\1\6\0ABCD" + b"\0\0\x80\0" + b"\0" * 16 + hw + b"\0" * 202 + b"\x63\x82\x53\x63"
                    + bytes([53, 1, kind]) + extra + b"\xff").ljust(300, b"\0")
        out = msg(3, bytes([50, 4, 10, 1, 2, 3]))       # first an old lease from elsewhere
        while True:
            s.sendto(out, ("255.255.255.255", 67))
            try:
                d = s.recv(1500)
            except socket.timeout:
                out = msg(1)
                continue
            assert len(d) >= 300 and d[4:8] == b"ABCD" and d[28:34] == hw
            kind = d[242]
            if kind == 2:
                out = msg(3, b"\x32\4" + d[16:20] + b"\x36\4" + d[245:249])
            elif kind == 5:
                sh("ip addr add %s/24 dev kjsw0" % socket.inet_ntoa(d[16:20]))
                return
            else:
                out = msg(1)

    def snmp(self):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind(("", 161))
        self.agent = s
        while True:
            try:
                d, peer = s.recvfrom(512)
            except OSError:
                return
            (_, msg), = ber(d)
            ver, com, (kind, pdu) = ber(msg)
            rid, _, _, (_, binds) = ber(pdu)
            (_, bind), = ber(binds)
            (_, oid), (vtag, val) = ber(bind)
            name, err = oid_text(oid), 0
            if name not in self.values:
                err = 2
            elif kind == 0xA3:
                if com[1] != (b"public" if "setpublic" in self.opts else b"private"):
                    continue
                if name == self.up + ".1.0":
                    self.values[name] = val.decode()
                elif name == self.up + ".2.0":
                    self.start = True
                else:
                    err = 2
            v = self.values.get(name, "")
            v = enc(4, v.encode()) if isinstance(v, str) else enc(2, bytes([v]))
            if err or kind == 0xA3:
                v = enc(vtag, val)
            # seen on a real switch: a set is answered without any variable
            binds = b"" if kind == 0xA3 and not err else enc(0x30, enc(6, oid) + v)
            s.sendto(enc(0x30, enc(*ver) + enc(*com) + enc(0xA2, enc(*rid) + enc(2, bytes([err]))
                     + enc(2, bytes([1 if err else 0])) + enc(0x30, binds))), peer)

    def upgrade(self):
        status = self.up + ".2.0"
        self.values[status] = 2
        if "nobackup" in self.opts:
            time.sleep(1)
            return 20
        server, name = self.values[self.up + ".1.0"].split("/")
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.settimeout(3)
        if "firewall" in self.opts:
            time.sleep(3)
            return 16
        s.sendto(b"\0\1" + name.encode() + b"\0octet\0", (server, 69))
        got, want, lost = b"", 1, 0
        while True:
            try:
                d, peer = s.recvfrom(600)
            except socket.timeout:
                return 16
            assert peer[1] != 69
            op, n = struct.unpack(">HH", d[:4])
            if op != 3:
                return 16
            lost += 1
            if "loss" in self.opts and lost % 40 == 0:
                continue
            if n == want:
                got += d[4:]
                want += 1
                if n == 1:
                    time.sleep(2.5)         # erasing flash
                if n == 50 and "reject" in self.opts:
                    return 18
                if len(d) < 516:
                    break                   # the last block is never confirmed
            s.sendto(b"\0\4" + d[2:4], peer)
        with open(self.result, "wb") as f:
            f.write(got)
        return 0

    def run(self):
        if "dhcp" in self.opts:
            self.dhcp()
        else:
            sh("ip addr add 192.168.1.215/24 dev kjsw0")
        threading.Thread(target=self.snmp, daemon=True).start()
        while True:
            time.sleep(0.2)
            if self.start:
                time.sleep(1)
                self.start = False
                st = self.upgrade()
                if st == 0:
                    time.sleep(1)
                    return                  # restart
                self.values[self.up + ".2.0"] = st


# -------------------------------------------------------------------- cases

def cleanup(pc, sw):
    for ns in (pc, sw):
        sh("ip netns pids %s | xargs -r kill" % ns, check=False)
        sh("ip netns del %s" % ns, check=False)


numbers = itertools.count()


def case(title, images, model, opts=(), args=(), typed="yes\n", kojot=None, expect=(), code=0, downloaded=True):
    pc, sw = ("kj%s%d-%d" % (x, os.getpid(), next(numbers)) for x in ("pc", "sw"))
    sh("""set -e
    ip netns add {pc}; ip netns add {sw}
    ip -n {pc} link set lo up; ip -n {sw} link set lo up
    ip -n {pc} link add kjbr type bridge
    ip -n {pc} link add kjp type veth peer name kjsw0 netns {sw}
    ip -n {sw} link set kjsw0 address {mac}
    ip -n {pc} link set kjp master kjbr; ip -n {pc} link set kjp up; ip -n {pc} link set kjbr up
    ip -n {pc} addr add 192.168.1.10/24 dev kjbr; ip -n {sw} link set kjsw0 up""".format(pc=pc, sw=sw, mac=MAC))
    tmp = tempfile.mkdtemp()
    log = open(os.path.join(tmp, "tapserver.log"), "wb")
    procs = []
    try:
        for i in images:
            shutil.copy(i, tmp)
        result = os.path.join(tmp, "received")
        stock = subprocess.Popen(["ip", "netns", "exec", sw, sys.executable, os.path.abspath(__file__),
                                  "--stock", model, ",".join(opts), result])
        procs.append(stock)

        def restart():
            stock.wait()
            if kojot is None or not os.path.exists(result):
                return
            sh("ip -n {sw} link set kjsw0 down".format(pc=pc, sw=sw))
            procs.append(subprocess.Popen(["ip", "netns", "exec", pc, os.path.join(HERE, "tapserver")],
                                          env=dict(os.environ, **kojot), stderr=log))
            time.sleep(0.3)
            sh("ip -n {pc} addr flush dev ktap0; ip -n {pc} link set ktap0 master kjbr".format(pc=pc, sw=sw))
        threading.Thread(target=restart, daemon=True).start()
        time.sleep(0.5)
        try:
            r = subprocess.run(["ip", "netns", "exec", pc, sys.executable, SCRIPT, "--images", tmp,
                                "--bind", "192.168.1.10", *args], input=typed.encode(),
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300)
            out, returned = r.stdout.decode(), r.returncode
        except subprocess.TimeoutExpired as e:
            out, returned = (e.stdout or b"").decode(), None
        bad = [e for e in expect if e not in out]
        if returned is None:
            bad.append("still running after 300 s")
        elif returned != code:
            bad.append("exit code %d, not %d" % (returned, code))
        want = next(i for i in images if "-%s-" % model in i)
        if downloaded != os.path.exists(result):
            bad.append("image downloaded: %s" % (not downloaded))
        elif downloaded and open(result, "rb").read() != open(want, "rb").read():
            bad.append("the switch received something else")
        text = "%-4s %s" % ("FAIL" if bad else "ok", title)
        if bad or "-v" in sys.argv:
            text += "\n     missing/wrong: %s\n     | %s" % (bad, out.replace("\r", "\n").replace("\n", "\n     | "))
        print(text, flush=True)
        return not bad
    finally:
        for p in procs:
            p.kill()
        log.close()
        cleanup(pc, sw)
        shutil.rmtree(tmp)


def main():
    images = [os.path.abspath(a) for a in sys.argv[1:] if a.endswith(".img")]
    if len(images) != 2:
        sys.exit(__doc__)
    fixed = ("--no-dhcp", "--switch", "192.168.1.215")
    done = ("Done: Kojot", MAC)
    with ThreadPoolExecutor(5) as pool:
        def run(*a, **k):
            return pool.submit(case, *a, **k)
        ok = [
            run("F28, fixed address", images, "f28", args=fixed, kojot={}, expect=done),
            run("F29, fixed address, lost packets", images, "f29", ("loss",), fixed, kojot={},
                 expect=done + ("switch it off and on once",)),
            run("F28, address from the script", images, "f28", ("dhcp",), ("--dhcp",), "yes\nn\n", {"DHCP": "1"},
                 done + ("Gave 192.168.1.100", "http://192.168.1.100/")),
            run("F29, Kojot falls back to 192.168.1.215", images, "f29", ("stale", "setpublic"), fixed,
                 kojot={"DHCP": "1"}, expect=done + ("http://192.168.1.215/",)),
            run("answering no changes nothing", images, "f28", args=fixed, typed="no\n",
                 expect=("Nothing was changed",), downloaded=False),
            run("unknown stock version", images, "f29", ("otherversion",), fixed, code=1,
                 expect=("Nothing was changed",), downloaded=False),
            run("no backup in the switch", images, "f28", ("nobackup",), fixed, code=1,
                 expect=("status 20", "'backup' command"), downloaded=False),
            run("request blocked by a firewall", images, "f28", ("firewall",), fixed, code=1,
                 expect=("status 16", "never arrived"), downloaded=False),
            run("image rejected halfway", images, "f29", ("reject",), fixed, code=1,
                 expect=("status 18", "Leave the switch on"), downloaded=False),
        ]
    sys.exit(0 if all(f.result() for f in ok) else 1)


if __name__ == "__main__":
    if sys.argv[1:2] == ["--stock"]:
        Stock(sys.argv[2], sys.argv[3].split(","), sys.argv[4]).run()
    else:
        main()
