#!/usr/bin/env python3
"""Web interface, settings file, TFTP update and kojot-admin.py against the
real network code (tapserver), in a throwaway network namespace.

    make -C test BOARD=f29 tapserver
    sudo python3 test/webtest.py f29 build/f29/kojot-f29-update.kfw

Linux, root, Python standard library only.
"""
import base64
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ADMIN = os.path.join(HERE, "..", "tools", "kojot-admin.py")
IP = "192.168.1.215"
bad = 0


def check(ok, what):
    global bad
    print(("ok   " if ok else "FAIL ") + what)
    bad += not ok


def req(path, body=None, headers=None):
    r = urllib.request.Request("http://%s%s" % (IP, path), data=body)
    r.add_header("Authorization", "Basic " + base64.b64encode(b"admin:admin").decode())
    if body is not None:
        r.add_header("X-Kojot", "1")
    for k, v in (headers or {}).items():
        r.add_header(k, v)
    with urllib.request.build_opener(urllib.request.ProxyHandler({})).open(r, timeout=20) as a:
        return a.read()


def js(path, body=None):
    return json.loads(req(path, body))


class Tftp(threading.Thread):
    """lose: every n-th packet to the switch is dropped"""

    def __init__(self, files, lose=0):
        super().__init__(daemon=True)
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.bind(("192.168.1.1", 69))
        self.files, self.lose, self.n, self.stopped = files, lose, 0, 0

    def send(self, s, d, peer):
        self.n += 1
        if not self.lose or self.n % self.lose:
            s.sendto(d, peer)

    def run(self):
        while True:
            d, peer = self.s.recvfrom(600)
            name = d[2:].split(b"\0")[0].decode()
            if name not in self.files:
                self.s.sendto(b"\0\5\0\1not found\0", peer)
                continue
            threading.Thread(target=self.serve, args=(self.files[name], peer), daemon=True).start()

    def serve(self, data, peer):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind(("192.168.1.1", 0))
        s.settimeout(0.3)
        for n in range(1, len(data) // 512 + 2):
            p = struct.pack(">HH", 3, n) + data[(n - 1) * 512:n * 512]
            for _ in range(20):
                self.send(s, p, peer)
                try:
                    a = s.recv(100)
                    if a[:2] == b"\0\5":
                        self.stopped += 1
                        return
                    if a == struct.pack(">HH", 4, n):
                        break
                except socket.timeout:
                    pass
            else:
                return


def tftp(ip, name, seconds=15):
    r = js("/api/tftp", ("ip=%s&file=%s" % (ip, name)).encode())
    if not r["ok"]:
        return r
    end = time.time() + seconds
    while time.time() < end:
        st = js("/api/status")["tftp"]
        if st["st"] != 1:
            return st
        time.sleep(0.2)
    return st


def start(board, *args, **env):
    p = subprocess.Popen([os.path.join(HERE, "tapserver"), *args], env=dict(os.environ, **env),
                         stderr=subprocess.DEVNULL)
    for _ in range(50):
        try:
            js("/api/status")
            return p
        except OSError:
            time.sleep(0.1)
    sys.exit("tapserver does not answer")


def admin(*args):
    p = subprocess.run([sys.executable, ADMIN, *args], env=dict(os.environ, KOJOT_PASSWORD="admin"),
                       capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


def small_mtu(kfw):
    """The switch behind a router whose other link takes only small packets,
    as with a VPN. The PC does not know and offers full-size segments."""
    def sh(cmd):
        subprocess.run(cmd, shell=True, check=True)

    pc = "kjfar%d" % os.getpid()
    get = ("ip netns exec %s curl -s --noproxy %s -m 12 -u admin:admin -H 'X-Kojot: 1' " % (pc, IP))
    page = req("/")
    sh("ip netns add " + pc)
    try:
        sh("""set -e
            ip link add kjr type veth peer name kjpc netns {pc}
            ip addr add 10.9.0.1/24 dev kjr; ip link set kjr up
            ip -n {pc} addr add 10.9.0.2/24 dev kjpc; ip -n {pc} link set kjpc up
            ip -n {pc} route add default via 10.9.0.1
            echo 1 > /proc/sys/net/ipv4/ip_forward""".format(pc=pc))
        # 1400: our packets fit. 1000: the router has to split them.
        for mtu in (1400, 1000):
            sh("ip link set kjr mtu %d" % mtu)
            r = subprocess.run(get + "http://%s/" % IP, shell=True, capture_output=True)
            check(r.returncode == 0 and r.stdout == page, "page through a link with MTU %d (%d of %d bytes)"
                  % (mtu, len(r.stdout), len(page)))
            if mtu < 1300:
                continue        # this end of the cable would silently drop what the PC sends
            r = subprocess.run(get + "--data-binary @- http://%s/api/firmware" % IP, shell=True,
                               input=kfw, capture_output=True)
            check(b'"ok":1' in r.stdout, "web update through a link with MTU %d: %s" % (mtu, r.stdout[:80]))
    finally:
        sh("ip netns del " + pc)


def main():
    board, kfw = sys.argv[1], open(sys.argv[2], "rb").read()
    nvl = 64 if board == "f29" else 16
    srv = start(board)

    check(js("/api/sfp") == {"id": "", "dd": ""}, "no SFP module")

    # the new settings one by one
    c = js("/api/config")
    check(c["nvl"] == nvl and c["qos"] == [0, 0] and c["igmp"] == [0, 8] and c["qinq"] == [0, 0], "defaults: all off")
    check(js("/api/ports", b"p0=1,0,1,desk,5,100000,2500&p1=0,4,0,old%2Cstyle")["ok"], "ports accepted")
    c = js("/api/config")
    check(c["ports"][0] == [1, 0, 1, "desk", 5, 100000, 2496], "priority and limits (to 32 kbit/s)")
    check(c["ports"][1] == [0, 4, 0, "old,style", 0, 0, 0], "port entry without the new fields")
    check(not js("/api/ports", b"p0=1,0,1,x,5,2000000,0")["ok"], "limit above 1 Gb/s refused")
    check(js("/api/traffic", b"qos=2&weighted=1&igmp=1&router=0&qinq=34984&cust=4")["ok"], "traffic accepted")
    c = js("/api/config")
    check(c["qos"] == [2, 1] and c["igmp"] == [1, 0] and c["qinq"] == [34984, 4], "traffic settings kept")
    check("tagged in none" in js("/api/traffic", b"cust=256").get("err", ""), "customer port that is tagged refused")
    check(not js("/api/traffic", b"router=9")["ok"] and not js("/api/traffic", b"qos=3")["ok"], "bad values refused")

    check(c["leds"] == 1 and js("/api/system", b"leds=0")["ok"] and js("/api/config")["leds"] == 0, "LEDs off")
    check("\nleds=off\n" in req("/config.txt").decode() and js("/api/status")["bd"].lower() == board, "LEDs in the file, model in the status")
    # settings file: there and back
    txt = req("/config.txt").decode()
    print("\n".join("     " + ln for ln in txt.splitlines()[:28]))
    check("pw=" not in txt.split("# Notes")[0], "no password in the file")
    check(js("/api/defaults", b"")["ok"] and js("/api/import", txt.encode())["ok"], "file loads")
    check(req("/config.txt").decode() == txt, "same settings after loading")
    r = js("/api/import", b"host=a\n\nLAN1=on,auto\n")
    check(r["err"] == "line 3: bad port line" and "host=a\n" not in req("/config.txt").decode(), "wrong line named, nothing changed")
    check(js("/api/import", b"# just this\r\nhost=short")["ok"] and js("/api/config")["host"] == "short", "file without a last newline")
    # everything in use, longest values
    big = "".join("%s=on,%s,on,7,1000000,1000000,fifteen letters\n" % (n, "auto" if n == "Fiber" else "1000full")
                  for n in ["LAN%d" % i for i in range(1, 9)] + ["Fiber"])
    big += "".join("vlan=%d,%s,fifteen letters\n" % (4094 - i, "TTTTTTTTT" if i else "UUUUUUUUU") for i in range(nvl))
    big += "mgmt=4094\nhost=twentythree-characters\nqinq=off\n"
    r = js("/api/import", big.encode())
    check(r["ok"], "full settings load: %s" % r)
    c = js("/api/config")
    check(len(c["vlans"]) == nvl and c["ports"][8][5] == 1000000, "full settings as JSON (%d bytes)" % len(json.dumps(c)))
    check(len([ln for ln in req("/config.txt").decode().splitlines() if ln.startswith("vlan=")]) == nvl, "full settings as text")
    r = js("/api/vlans", "&".join("v=%d,%d,%d,%s" % (4094 - i, 0 if i else 511, 511 if i else 0, "%C5%A1" * 7)
                                  for i in range(16)).encode())
    check(r["ok"], "VLAN table with non-ASCII names")
    r = js("/api/import", ("".join("vlan=%d,---------,\n" % (i + 1) for i in range(nvl + 1))).encode())
    check("line %d: too many" % (nvl + 1) in r.get("err", ""), "one VLAN too many")
    try:
        req("/api/import", b"host=x", {"X-Kojot": "0", "Authorization": "none"})
        check(False, "import needs the password")
    except urllib.error.HTTPError as e:
        check(e.code == 401, "import needs the password")

    # admin script
    tmp = tempfile.mkdtemp()
    code, out = admin("status", IP)
    check(code == 0 and board.upper() in out, "admin status: " + out.strip())
    code, out = admin("export", tmp, IP)
    check(code == 0 and os.path.exists(os.path.join(tmp, IP + ".txt")), "admin export")
    path = os.path.join(tmp, "new.txt")
    open(path, "w").write("host=no\nip=10.0.0.1\npw=other\nigmp=on\nLAN2=on,auto,on,0,0,64,lab\n")
    code, out = admin("load", path, "--no-save", IP)
    c = js("/api/config")
    check(code == 0 and c["host"] != "no" and c["ip"] == IP and c["ports"][1][6] == 64, "admin load leaves name and address: " + out.strip())
    open(path, "w").write("\nLAN2=nope\n")
    code, out = admin("load", path, "--no-save", IP)
    check(code == 1 and "line 2" in out, "admin load reports a wrong line: " + out.strip())

    # TFTP
    server = Tftp({"good.kfw": kfw, "text.txt": b"x" * 2000, "cut.kfw": kfw[:-1500],
                   "damaged.kfw": kfw[:3000] + b"\x12\x34" + kfw[3002:len(kfw) // 2]
                   + b"\x56\x78" + kfw[len(kfw) // 2 + 2:-900] + b"\x9a" + kfw[-899:]}, lose=0)
    server.start()
    check("does not have" in tftp("192.168.1.1", "none.kfw")["err"], "TFTP: missing file")
    check("not a Kojot" in tftp("192.168.1.1", "text.txt")["err"], "TFTP: wrong file")
    r = tftp("192.168.1.1", "cut.kfw")
    check(r["st"] == 3, "TFTP: cut file: " + r["err"])
    r = tftp("192.168.1.1", "damaged.kfw")
    check(r["st"] == 3, "TFTP: damaged file: " + r["err"])
    time.sleep(0.5)
    check(server.stopped == 1, "TFTP: server told to stop after a bad file (%d)" % server.stopped)
    check("does not answer" in tftp("192.168.1.77", "good.kfw")["err"], "TFTP: no such server")
    server.lose = 9
    r = tftp("192.168.1.1", "good.kfw", 60)
    check(r["st"] == 2 and r["pct"] >= 99, "TFTP: good file, every 9th packet lost: %s" % r)
    s = js("/api/status")
    check(s["fwi"]["other"] != "", "new firmware in the other slot: %s" % s["fwi"])
    srv.kill()
    srv.wait()

    srv = start(board)
    small_mtu(kfw)
    srv.kill()
    srv.wait()

    # SFP module
    for kind, dd in (("1", 224), ("2", 0)):
        srv = start(board, SFP=kind)
        time.sleep(3)
        m = js("/api/sfp")
        check(len(m["id"]) == 192 and len(m["dd"]) == dd, "SFP module %s: %s" % (kind, bytes.fromhex(m["id"][40:112])))
        srv.kill()
        srv.wait()

    # with packet loss toward the PC, settings and web update still work
    srv = start(board, "7")
    check(js("/api/import", big.encode())["ok"] and len(js("/api/config")["vlans"]) == nvl, "settings with packet loss")
    check(js("/api/firmware", kfw)["ok"], "web update with packet loss")
    srv.kill()
    shutil.rmtree(tmp)
    print("webtest FAILED (%d)" % bad if bad else "webtest ok")
    return 1 if bad else 0


if __name__ == "__main__":
    if os.environ.get("WEBTEST_NS") != "1":
        os.environ["WEBTEST_NS"] = "1"
        os.execvp("unshare", ["unshare", "--net", sys.executable, os.path.abspath(__file__), *sys.argv[1:]])
    sys.exit(main())
