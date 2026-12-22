#!/usr/bin/env python3
"""Install Kojot over the network on an Innbox F28 or F29 that still runs its
stock firmware. Needs only Python 3.8 or newer, nothing to install.

    python kojot-flash.py

Keep kojot-f28-<version>.img and kojot-f29-<version>.img in the same folder.
The script asks for everything it needs:

  1. which address of this PC to use (the network the switch is plugged into)
  2. whether to hand out addresses there (DHCP server, off unless you say so)
  3. which switch: found by itself if possible, otherwise you type its address

It reads the model, firmware version and MAC over SNMP, picks the matching
image, asks for a "yes", has the switch download the image from a built-in
TFTP server, then waits for Kojot and logs in once, which confirms it.

Windows asks whether Python may use the network: allow it, for public
networks too (a directly connected switch counts as one). Linux needs root
for the TFTP and DHCP ports: sudo python3 kojot-flash.py

How the stock upgrade works is described in docs/network-install.md and in
tools/mkstockimg.py of the source.
"""
import argparse
import base64
import http.client
import ipaddress
import json
import os
import random
import re
import socket
import struct
import subprocess
import sys
import threading
import time

WINDOWS = sys.platform == "win32"
LINUX = sys.platform.startswith("linux")

# Iskratel MIB, the same in both stock firmwares (docs/network-install.md)
MIB = "1.3.6.1.4.1.1332.1.1.6"
OID_PRODUCT = MIB + ".1.1.0"
OID_VERSION = MIB + ".1.2.0"
OID_MAC = MIB + ".2.5.0"


class Board:
    def __init__(self, name, product, hw_id, upgrade, versions):
        self.name = name
        self.product = product              # what OID_PRODUCT answers
        self.hw_id = hw_id                  # in the image header
        self.oid_path = upgrade + ".1.0"    # FirmwarePath, "ip/name.img"
        self.oid_start = upgrade + ".2.0"   # Firmware: set = start, get = status
        self.versions = versions            # stock versions the installer was made for


BOARDS = [
    Board("F28", "InnboxF28", 4, MIB + ".4.4", ("2.1.2-0.1",)),
    Board("F29", "InnboxF29", 5, MIB + ".6.4", ("2.2.1b1-0.1",)),
]

ST_RUNNING = 2
STATUS_ERRORS = {
    3: "the switch did not accept the file name or version",
    16: "the switch could not download the file (TFTP failed)",
    17: "the switch could not write its flash memory",
    18: "the switch rejected the image",
    19: "the switch did not accept the file name",
    20: "the switch has no backup copy of its stock firmware and refuses to upgrade",
    21: "the switch reported an unknown error",
}

ISKRATEL_OUI = bytes.fromhex("00d050")
FALLBACK_IP = "192.168.1.215"       # stock default and Kojot fallback address
LOGIN = ("admin", "admin")          # Kojot default
PATH_MAX = 64                       # longest FirmwarePath the stock firmware takes


class Problem(Exception):
    """Something the user has to know about; ends this attempt."""


def say(text=""):
    print(text, flush=True)


def mac_str(mac):
    return ":".join("%02x" % b for b in mac)


# ------------------------------------------------------------------- images

def _crc8_table():
    table = []
    for i in range(256):
        for _ in range(8):
            i = (i >> 1) ^ 0x8C if i & 1 else i >> 1
        table.append(i)
    return table


CRC8 = _crc8_table()


def crc8(data):
    crc = 0
    for b in data:
        crc = CRC8[crc ^ b]
    return crc


class Image:
    """A stock-format upgrade file made by tools/mkstockimg.py, checked the
    way the stock firmware checks it."""

    def __init__(self, path):
        self.path = path
        self.name = os.path.basename(path)
        with open(path, "rb") as f:
            self.data = f.read()
        if len(self.data) < 64:
            raise Problem("%s is too short to be an image" % self.name)
        hcrc, dcrc, length, _addr, self.hw_id, _var, kind = struct.unpack_from(">HHIIHHB", self.data)
        if hcrc != crc8(b"\0\0" + self.data[2:32]) or kind != 1:
            raise Problem("%s is not a network install image (use kojot-<board>-<version>.img)" % self.name)
        if length != len(self.data) - 32:
            raise Problem("%s is incomplete, download it again" % self.name)
        if crc8(self.data[32:].translate(bytes(b ^ (dcrc & 0xFF) for b in range(256)))) != dcrc:
            raise Problem("%s is damaged, download it again" % self.name)
        label = self.data[17:32].split(b"\0")[0].decode("ascii", "replace")
        if not label.startswith("kojot-"):
            raise Problem("%s is not a Kojot image" % self.name)
        self.version = label[len("kojot-"):]


def find_images(folder):
    """The newest valid image for each board: {hw_id: Image}."""
    found = {}
    for name in sorted(os.listdir(folder)):
        if not re.fullmatch(r"kojot-.*\.img", name, re.I):
            continue
        try:
            img = Image(os.path.join(folder, name))
        except (Problem, OSError) as e:
            say("  skipping: %s" % e)
            continue
        old = found.get(img.hw_id)
        if not old or version_key(img.version) > version_key(old.version):
            found[img.hw_id] = img
    return found


def version_key(v):
    return [int(n) for n in re.findall(r"\d+", v)]


# ---------------------------------------------------------- network adapters

class Adapter:
    def __init__(self, ip, prefix, name):
        self.ip = ip
        self.name = name
        self.net = ipaddress.ip_network("%s/%d" % (ip, prefix), strict=False)

    def reaches(self, ip):
        return ipaddress.ip_address(ip) in self.net

    def up(self):
        """Windows takes the address away while the cable has no link."""
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            s.bind((self.ip, 0))
            return True
        except OSError:
            return False
        finally:
            s.close()


def list_adapters():
    found = []
    try:
        if WINDOWS:
            out = subprocess.run(
                ["powershell", "-NoProfile", "-Command",
                 "[Console]::OutputEncoding=[Text.Encoding]::UTF8;"
                 "Get-NetIPAddress -AddressFamily IPv4 | "
                 "Select-Object IPAddress,PrefixLength,InterfaceAlias | ConvertTo-Json"],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=30).stdout
            rows = json.loads(out.decode("utf-8", "replace"))
            if isinstance(rows, dict):
                rows = [rows]
            found = [Adapter(r["IPAddress"], r["PrefixLength"], r["InterfaceAlias"]) for r in rows]
        elif LINUX:
            out = subprocess.run(["ip", "-j", "-4", "addr"], stdout=subprocess.PIPE,
                                 stderr=subprocess.DEVNULL, timeout=10).stdout
            found = [Adapter(a["local"], a["prefixlen"], r["ifname"])
                     for r in json.loads(out.decode()) if r for a in r.get("addr_info", [])]
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError):
        found = []
    if not found:
        try:
            ips = socket.gethostbyname_ex(socket.gethostname())[2]
        except OSError:
            ips = []
        found = [Adapter(ip, 24, "") for ip in ips]
    return [a for a in found if not a.ip.startswith("127.")]


def udp_socket(adapter, port, broadcast=False, shared=False):
    """A UDP socket on one adapter only. With broadcast=True it also sends and
    receives broadcasts there."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        if shared:
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        elif WINDOWS:
            s.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        host = adapter.ip
        if broadcast:
            s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
            if LINUX:       # there a socket bound to an address gets no broadcasts
                s.setsockopt(socket.SOL_SOCKET, 25, adapter.name.encode() + b"\0")  # SO_BINDTODEVICE
                host = ""
        s.bind((host, port))
        s.settimeout(0.5)
        return s
    except OSError:
        s.close()
        raise


def receive(sock):
    """(data, address), or None if there is nothing yet. Windows reports an
    earlier packet that nobody took as an error on the next receive."""
    try:
        return sock.recvfrom(2048)
    except socket.timeout:
        return None
    except ConnectionResetError:
        return None


# --------------------------------------------------------------------- SNMP

def tlv(tag, body):
    n = len(body)
    if n < 0x80:
        return bytes([tag, n]) + body
    size = (n.bit_length() + 7) // 8
    return bytes([tag, 0x80 | size]) + n.to_bytes(size, "big") + body


def ber_int(v):
    return tlv(2, v.to_bytes(v.bit_length() // 8 + 1, "big", signed=True))


def ber_oid(oid):
    parts = [int(x) for x in oid.split(".")]
    out = bytearray([parts[0] * 40 + parts[1]])
    for p in parts[2:]:
        chunk = [p & 0x7F]
        while p > 0x7F:
            p >>= 7
            chunk.append(0x80 | (p & 0x7F))
        out += bytes(reversed(chunk))
    return tlv(6, bytes(out))


def ber_next(data, pos):
    """(tag, body, position after it)"""
    tag, n = data[pos], data[pos + 1]
    pos += 2
    if n & 0x80:
        size = n & 0x7F
        n = int.from_bytes(data[pos:pos + size], "big")
        pos += size
    if pos + n > len(data):
        raise ValueError("truncated")
    return tag, data[pos:pos + n], pos + n


def ber_list(body):
    out, pos = [], 0
    while pos < len(body):
        tag, item, pos = ber_next(body, pos)
        out.append((tag, item))
    return out


class SnmpError(Exception):
    pass


class SnmpTimeout(SnmpError):
    pass


class Snmp:
    """SNMPv1 get and set of single values."""

    def __init__(self, adapter, ip):
        self.adapter = adapter
        self.ip = ip

    def _request(self, pdu_type, community, oid, value, tries, timeout):
        rid = random.randrange(1, 0x7FFFFFFF)
        name = ber_oid(oid)
        varbinds = tlv(0x30, tlv(0x30, name + value))
        pdu = tlv(pdu_type, ber_int(rid) + ber_int(0) + ber_int(0) + varbinds)
        packet = tlv(0x30, ber_int(0) + tlv(4, community.encode()) + pdu)
        try:
            sock = udp_socket(self.adapter, 0)
        except OSError:
            raise SnmpTimeout("the network adapter is down")
        try:
            for _ in range(tries):
                end = time.monotonic() + timeout
                try:
                    sock.sendto(packet, (self.ip, 161))
                except OSError:             # no link at the moment
                    time.sleep(timeout)
                    continue
                while time.monotonic() < end:
                    sock.settimeout(max(0.05, end - time.monotonic()))
                    try:
                        got = receive(sock)
                    except OSError:
                        break
                    if not got or got[1][0] != self.ip:
                        continue
                    try:
                        return self._parse(got[0], rid, name)
                    except (ValueError, IndexError):
                        continue
        finally:
            sock.close()
        raise SnmpTimeout("no answer")

    @staticmethod
    def _parse(data, rid, name):
        tag, body, _ = ber_next(data, 0)
        _version, _community, (ptype, pdu) = ber_list(body)[:3]
        if tag != 0x30 or ptype != 0xA2:
            raise ValueError("not a response")
        (_, got_rid), (_, err), _, (_, binds) = ber_list(pdu)
        if int.from_bytes(got_rid, "big", signed=True) != rid:
            raise ValueError("answer to something else")
        err = int.from_bytes(err, "big")
        if err:
            raise SnmpError("SNMP error %d" % err)
        if not binds:       # how the stock firmware answers a set
            return None
        (_, bind), = ber_list(binds)
        (otag, oid), (vtag, value) = ber_list(bind)
        if tlv(otag, oid) != name:
            raise ValueError("another OID")
        if vtag in (2, 0x41, 0x42, 0x43):
            return int.from_bytes(value, "big", signed=vtag == 2)
        return value

    def get(self, oid, tries=3, timeout=1.0):
        value = self._request(0xA0, "public", oid, tlv(5, b""), tries, timeout)
        if value is None:
            raise SnmpError("empty SNMP answer")
        return value

    def get_text(self, oid, **kw):
        v = self.get(oid, **kw)
        return v.split(b"\0")[0].decode("ascii", "replace").strip() if isinstance(v, bytes) else str(v)

    def set(self, oid, value, community, tries=3):
        """The answer does not say what was stored: read it back to know."""
        value = ber_int(value) if isinstance(value, int) else tlv(4, value.encode("ascii"))
        return self._request(0xA3, community, oid, value, tries, 1.5)


# --------------------------------------------------------------------- TFTP

class Tftp(threading.Thread):
    """Serves one file to one switch."""

    BLOCK = 512
    GIVE_UP = 45            # s without progress; the stock app erases flash between blocks

    def __init__(self, adapter):
        super().__init__(daemon=True)
        self.adapter = adapter
        try:
            self.sock = udp_socket(adapter, 69)
        except PermissionError:
            raise Problem("no permission to use the TFTP port (UDP 69)"
                          + ("" if WINDOWS else ": run this with sudo"))
        except OSError as e:
            raise Problem("cannot open the TFTP port (UDP 69) on %s: %s\n"
                          "Is another TFTP server (such as Tftpd64) running?" % (adapter.ip, e))
        self.lock = threading.Lock()
        self.run_id = 0             # raised to stop a transfer
        self.offer(None, None)

    def offer(self, image, client):
        with self.lock:
            self.run_id += 1
            self.image = image
            self.client = client
            self.peer = None
            self.requested = False
            self.sent = 0           # bytes the switch has confirmed
            self.done = False
            self.error = None

    def run(self):
        while True:
            try:
                got = receive(self.sock)
            except OSError:
                time.sleep(0.5)
                continue
            if got:
                self._request(*got)

    def _request(self, data, peer):
        parts = data[2:].split(b"\0")
        if len(data) < 4 or data[:2] != b"\0\1" or len(parts) < 2:
            return
        name = parts[0].decode("ascii", "replace").lstrip("/\\")
        with self.lock:
            if not self.image or peer[0] != self.client or name != self.image.name:
                reply = b"\0\5\0\1not found\0"
            elif parts[1].lower() != b"octet":
                reply = b"\0\5\0\4octet mode only\0"
            else:
                reply = None
                if peer == self.peer:       # repeated request, already being answered
                    return
                self.peer = peer
                self.run_id += 1
                self.requested = True
                self.sent = 0
                self.done = False
                self.error = None
                args = (self.run_id, self.image.data, peer)
        if reply:
            try:
                self.sock.sendto(reply, peer)
            except OSError:
                pass
        else:
            threading.Thread(target=self._send, args=args, daemon=True).start()

    def _update(self, run_id, **fields):
        with self.lock:
            if self.run_id != run_id:
                return False
            for k, v in fields.items():
                setattr(self, k, v)
            return True

    def _send(self, run_id, data, peer):
        try:
            sock = udp_socket(self.adapter, 0)
        except OSError as e:
            self._update(run_id, error=str(e))
            return
        with sock:
            blocks = len(data) // self.BLOCK + 1    # the last one is always short
            for n in range(1, blocks + 1):
                body = data[(n - 1) * self.BLOCK:n * self.BLOCK]
                packet = struct.pack(">HH", 3, n & 0xFFFF) + body
                result = self._send_block(sock, run_id, packet, n, peer,
                                          8 if n == blocks else self.GIVE_UP)
                if result == "stopped":
                    return
                if result and n < blocks:
                    self._update(run_id, error=result)
                    return
                # the stock app may close without confirming the last block:
                # what it does next tells whether it got it
                self._update(run_id, sent=min(n * self.BLOCK, len(data)))
            self._update(run_id, done=True)

    def _send_block(self, sock, run_id, packet, n, peer, give_up):
        """None once confirmed, otherwise why not."""
        end = time.monotonic() + give_up
        wait = 1.0
        while time.monotonic() < end:
            if not self._update(run_id):
                return "stopped"
            try:
                sock.sendto(packet, peer)
            except OSError:
                time.sleep(0.5)
                continue
            resend = time.monotonic() + wait
            wait = min(wait * 1.5, 5.0)
            while time.monotonic() < resend:
                sock.settimeout(max(0.05, resend - time.monotonic()))
                try:
                    got = receive(sock)
                except OSError:
                    break
                if not got or got[1] != peer or len(got[0]) < 4:
                    continue
                op, num = struct.unpack_from(">HH", got[0])
                if op == 5:
                    return "the switch stopped the download: %s" % \
                        got[0][4:].split(b"\0")[0].decode("ascii", "replace")
                if op == 4 and num == n & 0xFFFF:
                    return None
                # old confirmations are ignored; resending on them would
                # double every following packet
        return "the switch stopped answering during the download"


# --------------------------------------------------------------------- DHCP

DHCP_MAGIC = b"\x63\x82\x53\x63"
DISCOVER, OFFER, REQUEST, DECLINE, ACK, NAK = 1, 2, 3, 4, 5, 6


def dhcp_parse(data):
    """(fixed part, {option: value}) or None"""
    if len(data) < 241 or data[236:240] != DHCP_MAGIC or data[1:3] != b"\1\6":
        return None
    opts, pos = {}, 240
    while pos < len(data) and data[pos] != 255:
        if data[pos] == 0:
            pos += 1
            continue
        if pos + 2 > len(data) or pos + 2 + data[pos + 1] > len(data):
            break
        opts[data[pos]] = data[pos + 2:pos + 2 + data[pos + 1]]
        pos += 2 + data[pos + 1]
    return data[:236], opts


def dhcp_options(items):
    return DHCP_MAGIC + b"".join(bytes([k, len(v)]) + v for k, v in items) + b"\xff"


class Dhcp(threading.Thread):
    """Hands out addresses to switches on one adapter, or (serve=False) only
    listens which address a switch asks for, to find it again after flashing."""

    LEASE = 3600

    def __init__(self, adapter, serve, any_device=False):
        super().__init__(daemon=True)
        self.adapter = adapter
        self.serve = serve
        self.any_device = any_device
        self.sock = None
        self.seen = {}              # mac -> address it has, asks for or was given
        self.ignored = set()
        self.messages = []          # for the main thread to print
        self.leases = {}
        self.pool = self._pool()
        try:
            self.sock = udp_socket(adapter, 67, broadcast=True)
        except OSError as e:
            if serve:
                raise Problem("cannot open the DHCP server port (UDP 67) on %s: %s%s" % (
                    adapter.ip, e, "" if WINDOWS else "\nRun this with sudo; is another DHCP server running?"))

    def _pool(self):
        net = self.adapter.net
        if net.prefixlen < 24:
            net = ipaddress.ip_network("%s/24" % self.adapter.ip, strict=False)
        hosts = [str(h) for h in net.hosts()]
        if len(hosts) > 200:
            hosts = hosts[99:199]
        return [h for h in hosts if h not in (self.adapter.ip, FALLBACK_IP)]

    def start(self):
        if self.sock:
            super().start()

    def run(self):
        was_up = True
        while True:
            try:
                got = receive(self.sock) if self.sock else None
            except OSError:
                got = None
                time.sleep(0.5)
            if got:
                try:
                    self._packet(got[0])
                except OSError:
                    pass            # link just went away; the switch asks again
                continue
            up = self.adapter.up()
            if (up and not was_up) or not self.sock:    # link is back: start afresh
                try:
                    if self.sock:
                        self.sock.close()
                    self.sock = None
                    self.sock = udp_socket(self.adapter, 67, broadcast=True)
                except OSError:
                    time.sleep(0.5)
            was_up = up

    def _packet(self, data):
        parsed = dhcp_parse(data)
        if not parsed or data[0] != 1:
            return
        head, opts = parsed
        mac = head[28:34]
        kind = opts.get(53, b"\0")[0]
        ciaddr = socket.inet_ntoa(head[12:16])
        wanted = socket.inet_ntoa(opts[50]) if len(opts.get(50, b"")) == 4 else None
        server = socket.inet_ntoa(opts[54]) if len(opts.get(54, b"")) == 4 else None
        if ciaddr == "0.0.0.0":
            ciaddr = None

        if self.serve and kind == REQUEST and server and server != self.adapter.ip:
            self.serve = False
            self.messages.append("WARNING: there is another DHCP server here (%s). "
                                 "This one stopped handing out addresses." % server)
        if not self.serve:
            if kind == REQUEST and (wanted or ciaddr):
                self.seen[mac] = wanted or ciaddr
            return
        if not self.any_device and mac[:3] != ISKRATEL_OUI:
            if mac not in self.ignored:
                self.ignored.add(mac)
                self.messages.append("Ignoring %s asking for an address: not an Iskratel MAC "
                                     "(--dhcp-any answers everybody)." % mac_str(mac))
            return

        ip = self.leases.get(mac)
        if kind == DECLINE:
            if ip in self.pool:
                self.pool.remove(ip)
            self.leases.pop(mac, None)
        elif kind == DISCOVER:
            if not ip:
                free = [p for p in self.pool if p not in self.leases.values()]
                if not free:
                    self.messages.append("No free address left to hand out.")
                    return
                ip = self.leases[mac] = free[0]
            self._reply(head, OFFER, ip)
        elif kind == REQUEST:
            if ip and (wanted or ciaddr) == ip:
                self._reply(head, ACK, ip, ciaddr)
                if self.seen.get(mac) != ip:
                    self.messages.append("Gave %s to %s." % (ip, mac_str(mac)))
                self.seen[mac] = ip
            else:                       # an address from another network
                self._reply(head, NAK, None)

    def _reply(self, head, kind, ip, ciaddr=None):
        packet = (b"\2\1\6\0" + head[4:8] + b"\0\0" + head[10:12]
                  + socket.inet_aton(ciaddr or "0.0.0.0") + socket.inet_aton(ip or "0.0.0.0")
                  + b"\0" * 8 + head[28:44] + b"\0" * 192)
        items = [(53, bytes([kind])), (54, socket.inet_aton(self.adapter.ip))]
        if kind != NAK:
            items += [(51, struct.pack(">I", self.LEASE)), (1, self.adapter.net.netmask.packed)]
        packet = (packet + dhcp_options(items)).ljust(300, b"\0")
        self.sock.sendto(packet, (ciaddr or "255.255.255.255", 68))


def other_dhcp_server(adapter, seconds=4):
    """Address of a DHCP server that is already there, None if none answered.
    Raises OSError if it can't be checked."""
    mac = b"\x02" + bytes(random.randrange(256) for _ in range(5))
    xid = struct.pack(">I", random.getrandbits(32))
    packet = (b"\1\1\6\0" + xid + b"\0\0\x80\0" + b"\0" * 16 + mac + b"\0" * 202
              + dhcp_options([(53, bytes([DISCOVER])), (55, b"\1\3")])).ljust(300, b"\0")
    with udp_socket(adapter, 68, broadcast=True, shared=True) as sock:
        end = time.monotonic() + seconds
        resend = 0
        while time.monotonic() < end:
            if time.monotonic() >= resend:
                sock.sendto(packet, ("255.255.255.255", 67))
                resend = time.monotonic() + 1.5
            got = receive(sock)
            parsed = dhcp_parse(got[0]) if got else None
            if parsed and got[0][0] == 2 and got[0][4:8] == xid:
                server = parsed[1].get(54)
                return socket.inet_ntoa(server) if server and len(server) == 4 else got[1][0]
    return None


# ------------------------------------------------------------- Kojot web UI

def kojot_status(adapter, ip, log_in):
    """None if there is no Kojot at this address. With log_in the parsed
    /api/status, which also makes the switch keep the firmware; {} if the
    default password does not work."""
    def request(path, headers):
        c = http.client.HTTPConnection(ip, 80, timeout=4, source_address=(adapter.ip, 0))
        try:
            c.request("GET", path, headers=headers)
            r = c.getresponse()
            return r.status, r.getheader("WWW-Authenticate") or "", r.read()
        finally:
            c.close()

    try:
        code, realm, body = request("/api/status", {})
        if code != 401 or 'realm="switch"' not in realm or b"login required" not in body:
            return None
        if not log_in:
            return {}
        token = base64.b64encode(":".join(LOGIN).encode()).decode()
        code, _, body = request("/api/status", {"Authorization": "Basic " + token})
        return json.loads(body.decode("utf-8", "replace")) if code == 200 else {}
    except (OSError, http.client.HTTPException, ValueError):
        return None


# ------------------------------------------------------------------ dialogue

def ask(prompt, default=None):
    text = input(prompt + (" [%s]" % default if default else "") + ": ").strip()
    return text or default or ""


def ask_yes(prompt):
    return input(prompt + " [y/N]: ").strip().lower() in ("y", "yes")


def choose_adapter(wanted):
    while True:
        adapters = list_adapters()
        if wanted:
            for a in adapters:
                if a.ip == wanted:
                    return a
            raise Problem("this PC has no adapter with the address %s" % wanted)
        usable = [a for a in adapters if not a.ip.startswith("169.254.") and a.up()]
        say("Addresses of this PC:")
        for i, a in enumerate(usable, 1):
            say("  %d) %-18s %s" % (i, "%s/%d" % (a.ip, a.net.prefixlen), a.name))
        if not usable:
            say("  (none)")
        say("If the one you want is missing: plug in the cable, switch the other end on, and give")
        say("the adapter a fixed address such as 192.168.1.10, mask 255.255.255.0.")
        text = ask("Which one is the switch connected to? (number, Enter = look again)")
        if text.isdigit() and 1 <= int(text) <= len(usable):
            return usable[int(text) - 1]
        say()


def choose_dhcp(adapter, args):
    """The DHCP thread, serving or only listening."""
    serve = args.dhcp
    if serve is None:
        say()
        say("The script can hand out an address to the switch (DHCP server). Use that only when")
        say("the switch is connected straight to this PC, not on a network with a router.")
        serve = ask_yes("Hand out addresses on %s?" % adapter.ip)
    if serve:
        say("Looking for another DHCP server...")
        try:
            other = other_dhcp_server(adapter)
            if other:
                say("%s already hands out addresses here, so this script will not." % other)
                serve = False
        except OSError as e:
            say("Could not check for another DHCP server (%s)." % e)
            serve = ask_yes("Is the switch connected straight to this PC, with nothing else on that cable?")
    return Dhcp(adapter, serve, args.dhcp_any)


class Switch:
    def __init__(self, ip, product, version, mac):
        self.ip = ip
        self.product = product
        self.version = version
        self.mac = mac              # bytes, or None
        self.board = next((b for b in BOARDS if b.product == product), None)


def identify(adapter, ip, tries=2):
    """The stock switch at this address, or None if nothing answers SNMP."""
    snmp = Snmp(adapter, ip)
    try:
        product = snmp.get_text(OID_PRODUCT, tries=tries)
    except SnmpTimeout:
        return None
    except SnmpError:
        product = ""
    if not product.startswith("Innbox"):
        raise Problem("%s answers SNMP, but it is not an Innbox F28 or F29" % ip)
    try:
        version = snmp.get_text(OID_VERSION)
        digits = re.sub("[^0-9a-fA-F]", "", snmp.get_text(OID_MAC))
    except SnmpError as e:
        raise Problem("could not read the version and MAC of %s: %s" % (ip, e))
    return Switch(ip, product, version, bytes.fromhex(digits) if len(digits) == 12 else None)


def show_messages(dhcp):
    while dhcp.messages:
        say(dhcp.messages.pop(0))


def search(adapter, dhcp, done):
    """Look for a stock switch until one is found; Ctrl+C gives up."""
    say()
    say("Looking for a switch. Plug it in and switch it on; this can take a minute.")
    say("(Ctrl+C to type an address instead)")
    kojots = set()
    try:
        while True:
            ips = [ip for mac, ip in list(dhcp.seen.items()) if mac not in done]
            if adapter.reaches(FALLBACK_IP):
                ips.append(FALLBACK_IP)
            for ip in ips:
                show_messages(dhcp)
                try:
                    sw = identify(adapter, ip, tries=1)
                except Problem:
                    continue
                if sw and sw.board and sw.mac not in done:
                    return sw
                if not sw and ip not in kojots and kojot_status(adapter, ip, False) is not None:
                    kojots.add(ip)
                    say("The switch at %s already runs Kojot; update it on its web page." % ip)
            show_messages(dhcp)
            time.sleep(1)
    except KeyboardInterrupt:
        say()
        return None


def ask_switch(adapter):
    while True:
        text = ask("Address of the switch", FALLBACK_IP if adapter.reaches(FALLBACK_IP) else None)
        try:
            ip = str(ipaddress.IPv4Address(text))
        except ValueError:
            say("That is not an IP address.")
            continue
        try:
            sw = check_address(adapter, ip)
        except Problem as e:
            say(str(e))
            continue
        return sw


def check_address(adapter, ip):
    if not adapter.reaches(ip):
        say("Note: %s is not in the network of %s, the switch may not be able to reach this PC." % (ip, adapter.ip))
    sw = identify(adapter, ip)
    if not sw:
        if kojot_status(adapter, ip, False) is not None:
            raise Problem("The switch at %s already runs Kojot; update it on its web page with the .kfw file." % ip)
        raise Problem("No answer from %s. Is it the right address, and is the switch on?" % ip)
    return sw


# ------------------------------------------------------------------ flashing

def firewall_hint():
    if WINDOWS:
        return ("The switch's request never arrived here. The Windows Firewall is probably blocking\n"
                "Python: allow it for private and public networks and try again.")
    return "The switch's request never arrived here. Is a firewall blocking UDP port 69?"


def start_upgrade(snmp, board, path):
    """Set the file and start. Returns the status from before the start."""
    try:
        before = snmp.get(board.oid_start)
    except SnmpError as e:
        raise Problem("the switch does not answer the upgrade status: %s" % e)
    if before == ST_RUNNING:
        raise Problem("the switch is already busy with an upgrade; wait or restart it")
    for community in ("private", "public"):
        try:
            snmp.set(board.oid_path, path, community)
            if snmp.get_text(board.oid_path) == path:
                break
        except SnmpError:
            pass
    else:
        raise Problem("the switch did not accept the file name over SNMP")
    try:
        # only once: a lost answer does not mean a lost request
        snmp.set(board.oid_start, 1, community, tries=1)
    except SnmpTimeout:
        pass
    except SnmpError as e:
        raise Problem("the switch refused to start the upgrade (%s)" % e)
    return before


def watch_download(snmp, board, tftp, before):
    """Returns once the switch has the whole image and restarts."""
    started = time.monotonic()
    running = False
    shown = -1
    silent = 0
    finished = None
    interrupted = 0
    while True:
        try:
            now = time.monotonic()
            pct = tftp.sent * 100 // len(tftp.image.data)
            if pct != shown:
                shown = pct
                print("\r  %3d%% of %d KB" % (pct, len(tftp.image.data) // 1024), end="", flush=True)
            if tftp.done and not finished:
                finished = now
                say()
                say("Downloaded. The switch checks the image and restarts...")
            if tftp.error:
                say()
                raise Problem(tftp.error)

            try:
                status = snmp.get(board.oid_start, tries=1)
                silent = 0
            except SnmpError:
                status = None
                silent += 1
            if status == ST_RUNNING:
                running = True
            # an old error stays readable until the new upgrade has begun
            fresh = running or tftp.requested or status != before or now - started > 15
            if status in STATUS_ERRORS and fresh:
                say()
                text = "%s (status %d)" % (STATUS_ERRORS[status], status)
                if status == 16 and not tftp.requested:
                    text += "\n" + firewall_hint()
                if status == 20:
                    text += ("\nThis unit needs the 'backup' command on its serial console once, "
                             "see docs/network-install.md in the Kojot repository.")
                raise Problem(text)
            if finished:
                if silent >= 3:
                    return
                if now - finished > 120:
                    raise Problem("the switch has the image but did not restart (status %s)" % status)
            elif not tftp.requested and now - started > 60:
                say()
                if not running:
                    raise Problem("the switch did not start the upgrade (status %s)" % status)
                raise Problem("the switch did not ask for the file.\n" + firewall_hint())
            time.sleep(0.5)
        except KeyboardInterrupt:
            if time.monotonic() - interrupted < 5:
                raise
            interrupted = time.monotonic()
            say()
            say("The switch is being flashed. Press Ctrl+C again to really stop.")


def wait_for_kojot(adapter, dhcp, sw, seconds=300):
    """(address, status) of the flashed switch, or None."""
    end = time.monotonic() + seconds
    others = set()
    while time.monotonic() < end:
        show_messages(dhcp)
        ips = [dhcp.seen.get(sw.mac), sw.ip, FALLBACK_IP if adapter.reaches(FALLBACK_IP) else None]
        for ip in dict.fromkeys(i for i in ips if i and i not in others):
            st = kojot_status(adapter, ip, True)
            if st is None:
                continue
            if sw.mac and st.get("mac", "").lower() != mac_str(sw.mac):
                others.add(ip)      # another Kojot
                continue
            if st:
                return ip, st
        time.sleep(1)
    return None


def flash(adapter, dhcp, tftp, sw, images, args):
    board = sw.board
    if not board:
        raise Problem("no Kojot for this model (%s)" % sw.product)
    say()
    say("  Model     %s" % sw.product)
    say("  Address   %s" % sw.ip)
    say("  MAC       %s" % (mac_str(sw.mac) if sw.mac else "unknown"))
    say("  Firmware  %s (stock)" % sw.version)
    image = images.get(board.hw_id)
    if not image:
        raise Problem("no image for the %s: put kojot-%s-<version>.img next to this script"
                      % (board.name, board.name.lower()))
    say("  Install   %s (Kojot %s)" % (image.name, image.version))
    say()
    if sw.version not in board.versions and not args.any_version:
        raise Problem("the installer was made for stock firmware %s and may brick another version.\n"
                      "Nothing was changed. (--any-version tries it anyway)" % " or ".join(board.versions))
    path = "%s/%s" % (adapter.ip, image.name)
    # the stock app wants .img and compares what follows the first "-" with its own version
    if len(path) > PATH_MAX or image.name[:-4].partition("-")[2] == sw.version or not image.name.endswith(".img"):
        raise Problem("the switch would not accept the file name %s; use the original name" % image.name)

    say("This replaces the stock firmware and its settings. Going back needs a BDM probe and a")
    say("stock flash dump. Check that the MAC is the one on the label.")
    if input('Type "yes" to flash this switch: ').strip().lower() != "yes":
        say("Nothing was changed.")
        return False

    # it may be another one by now
    again = identify(adapter, sw.ip)
    if not again or (again.product, again.version, again.mac) != (sw.product, sw.version, sw.mac):
        raise Problem("the switch at %s is not the same any more. Nothing was changed." % sw.ip)

    dhcp.seen.pop(sw.mac, None)     # from here on only what Kojot asks for counts
    tftp.offer(image, sw.ip)
    say()
    say("Flashing. Do not switch it off.")
    try:
        before = start_upgrade(Snmp(adapter, sw.ip), board, path)
        try:
            watch_download(Snmp(adapter, sw.ip), board, tftp, before)
        except Problem as e:
            raise Problem("%s\nThe stock firmware should still be running. Leave the switch on and try again." % e)
    finally:
        tftp.offer(None, None)

    say("Installing. Still do not switch it off; this takes up to a minute, then Kojot needs")
    say("an address (about 35 s more without a DHCP server).")
    try:
        found = wait_for_kojot(adapter, dhcp, sw)
    except KeyboardInterrupt:
        found = None
        say()
    if not found:
        raise Problem("the image was delivered, but I could not find the switch afterwards.\n"
                      "It may have an address I don't know: look in your DHCP server for %s, or connect it\n"
                      "straight to a PC with a 192.168.1.x address and open http://%s/ after a minute."
                      % (mac_str(sw.mac) if sw.mac else "its MAC", FALLBACK_IP))
    ip, st = found
    say()
    say("Done: Kojot %s runs on %s at http://%s/ (login %s / %s)." % (st.get("fw"), st.get("mac"), ip, *LOGIN))
    if st.get("fw") != image.version:
        say("Note: that is not the version of the image, %s." % image.version)
    if board.name == "F29":
        say("Now switch it off and on once: only that arms its watchdog.")
    return True


def main():
    p = argparse.ArgumentParser(description="Install Kojot on a stock Innbox F28 or F29 over the network.",
                                epilog="Without options it asks for everything.")
    p.add_argument("--bind", metavar="IP", help="address of this PC to use")
    p.add_argument("--dhcp", action="store_true", default=None, help="hand out addresses to switches")
    p.add_argument("--no-dhcp", dest="dhcp", action="store_false", help="don't, and don't ask")
    p.add_argument("--dhcp-any", action="store_true", help="hand out addresses to any device, not only Iskratel MACs")
    p.add_argument("--switch", metavar="IP", help="address of the switch")
    p.add_argument("--images", metavar="FOLDER", default=os.path.dirname(os.path.abspath(__file__)),
                   help="where the .img files are (default: next to this script)")
    p.add_argument("--any-version", action="store_true", help="flash unknown stock versions too (may brick the switch)")
    args = p.parse_args()

    say("Kojot network installer for Innbox F28 and F29")
    say()
    try:
        images = find_images(args.images)
    except OSError as e:
        raise Problem("cannot read the image folder: %s" % e)
    for b in BOARDS:
        say("  %s image: %s" % (b.name, images[b.hw_id].name if b.hw_id in images else "none"))
    if not images:
        raise Problem("no kojot-f28-<version>.img or kojot-f29-<version>.img in %s" % args.images)
    say()

    adapter = choose_adapter(args.bind)
    tftp = Tftp(adapter)
    tftp.start()
    dhcp = choose_dhcp(adapter, args)
    dhcp.start()

    done = set()
    while True:
        try:
            if args.switch:
                sw = check_address(adapter, args.switch)
            else:
                sw = (search(adapter, dhcp, done) if dhcp.serve else None) or ask_switch(adapter)
            if flash(adapter, dhcp, tftp, sw, images, args):
                done.add(sw.mac)
        except Problem as e:
            say()
            say("Stopped: %s" % e)
            if args.switch:
                return 1
        if args.switch:
            return 0
        say()
        if not ask_yes("Continue with another switch (or try again)?"):
            return 0


if __name__ == "__main__":
    code = 1
    try:
        code = main()
    except Problem as e:
        say()
        say("Stopped: %s" % e)
    except (KeyboardInterrupt, EOFError):
        say()
    if WINDOWS and sys.stdin.isatty() and len(sys.argv) == 1:
        try:
            input("Press Enter to close.")
        except (KeyboardInterrupt, EOFError):
            pass
    sys.exit(code)
