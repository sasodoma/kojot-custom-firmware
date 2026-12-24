#!/usr/bin/env python3
"""Look after many Kojot switches at once, through their web interface.

    kojot-admin.py status  SWITCH...
    kojot-admin.py update  FILE.kfw [FILE.kfw] SWITCH...
    kojot-admin.py export  FOLDER SWITCH...
    kojot-admin.py load    SETTINGS.txt SWITCH...

SWITCH is an address (192.168.1.20), a range (192.168.1.20-35) or @list.txt,
a file with one address per line. The switches are done one after another,
and the script stops at the first one that fails unless --keep-going is given.

  update   installs a firmware update and waits until the switch is back.
           Give both .kfw files to update F28 and F29 units in one go.
  export   saves each switch's settings as FOLDER/<address>.txt
  load     loads a settings file (as from "export", or only a few lines of
           one) and saves it in the switch. The hostname, address and password
           lines are left out unless --with-address or --with-password is given.

The password is asked for, or taken from the KOJOT_PASSWORD environment
variable. Needs Kojot 0.13 for export and load; update works with any version.
Python 3 standard library only.
"""
import argparse
import base64
import getpass
import ipaddress
import json
import os
import re
import struct
import sys
import time
import urllib.error
import urllib.request

OWN_KEYS = ("host", "dhcp", "ip", "mask", "gw")
BOARDS = {0x46323900: "F29", 0x46323800: "F28"}
BACK_WITHIN = 120           # s for a switch to restart


class Problem(Exception):
    pass


class Switch:
    def __init__(self, addr, password):
        self.addr = addr
        self.auth = "Basic " + base64.b64encode(("admin:" + password).encode()).decode()

    def request(self, path, body=None, timeout=10):
        req = urllib.request.Request("http://%s%s" % (self.addr, path), data=body)
        req.add_header("Authorization", self.auth)
        if body is not None:
            req.add_header("X-Kojot", "1")
            req.add_header("Content-Type", "application/octet-stream")
        # never through a web proxy: these are local devices
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        try:
            with opener.open(req, timeout=timeout) as r:
                return r.read()
        except urllib.error.HTTPError as e:
            if e.code == 401:
                raise Problem("wrong password")
            if e.code == 404:
                raise Problem("this firmware is too old for that (needs 0.13)")
            raise Problem("the switch answered: %s %s" % (e.code, e.reason))
        except OSError as e:            # URLError and timeouts included
            raise Problem("not reachable (%s)" % getattr(e, "reason", e))

    def status(self, timeout=10):
        try:
            s = json.loads(self.request("/api/status", timeout=timeout))
            s["fw"], s["up"], s["fwi"]
            return s
        except (ValueError, KeyError, TypeError):
            raise Problem("this is not a Kojot switch")

    def post(self, path, body=b"", timeout=30):
        """The error message, or None"""
        try:
            r = json.loads(self.request(path, body, timeout))
        except ValueError:
            raise Problem("unexpected answer")
        return None if r.get("ok") else str(r.get("err", "refused"))


# ---------------------------------------------------------------- commands

def cmd_status(sw, args):
    s = sw.status()
    ports = [n for n, p in zip(["LAN%d" % i for i in range(1, 9)] + ["Fiber"], s["p"]) if p[0]]
    print("%-15s %-20s %-4s %-8s up %dd %02d:%02d  %s%s%s" % (
        sw.addr, s["host"], s.get("bd", "?"), s["fw"], s["up"] // 86400, s["up"] // 3600 % 24,
        s["up"] // 60 % 60, " ".join(ports) or "no links",
        "  NOT SAVED" if s["dirty"] else "", "" if all(s["sw"]) else "  SWITCH CHIP MISSING"))


def read_kfw(path):
    data = open(path, "rb").read()
    if len(data) < 64 or data[:4] != b"KFW1":
        raise SystemExit("%s is not a Kojot update file" % path)
    board = BOARDS.get(struct.unpack_from(">I", data, 0x2C)[0], "F29")
    return board, data[0x1C:0x2C].rstrip(b"\0").decode("ascii", "replace"), data


def cmd_update(sw, args):
    s = sw.status()
    files = args.kfw
    if "bd" in s:
        files = [f for f in files if f[0] == s["bd"]]
        if not files:
            raise Problem("this is an %s, no update file for it was given" % s["bd"])
    if all(f[1] == s["fw"] for f in files):
        print("%s: already has %s" % (sw.addr, s["fw"]))
        return
    if s["dirty"]:
        raise Problem("has settings that are not saved; save them or restart the switch first")
    for i, (board, version, data) in enumerate(files):
        # before 0.13 the switch doesn't say which model it is, but it
        # refuses the wrong file
        print("%s: %s -> %s (%s file)..." % (sw.addr, s["fw"], version, board), flush=True)
        err = sw.post("/api/firmware", data, timeout=120)
        if not err:
            break
        if i + 1 == len(files) or "another switch model" not in err:
            raise Problem("update refused: %s" % err)
    time.sleep(4)
    end = time.monotonic() + BACK_WITHIN
    while time.monotonic() < end:
        try:
            n = sw.status(timeout=3)    # also tells the switch to keep the new firmware
        except Problem:
            time.sleep(2)
            continue
        if n["up"] < s["up"] or n["fw"] != s["fw"]:
            if n["fw"] != version:
                raise Problem("restarted with %s instead of %s" % (n["fw"], version))
            print("%s: running %s" % (sw.addr, version))
            return
        time.sleep(2)
    raise Problem("has not come back after the update. If the new firmware does not work, the "
                  "switch returns to the old one by itself within about 15 minutes")


def cmd_export(sw, args):
    text = sw.request("/config.txt")
    os.makedirs(args.folder, exist_ok=True)
    path = os.path.join(args.folder, sw.addr + ".txt")
    with open(path, "wb") as f:
        f.write(text)
    print("%s: %s" % (sw.addr, path))


def cmd_load(sw, args):
    if sw.status()["dirty"] and not args.no_save:
        raise Problem("has other settings that are not saved; save them or restart the switch first")
    err = sw.post("/api/import", args.settings)
    if err:
        raise Problem("settings refused: %s" % err)
    if args.no_save:
        print("%s: applied, not saved" % sw.addr)
        return
    if args.moves:
        print("%s: applied. The address may have changed: open the switch at its new address and "
              "click Save there" % sw.addr)
        return
    time.sleep(1)                       # applied 0.3 s after the answer
    err = sw.post("/api/save")
    if err:
        raise Problem("could not save: %s" % err)
    print("%s: loaded and saved" % sw.addr)


def read_settings(path, with_address, with_password):
    """The file without the lines that are not wanted. They are blanked, not
    removed, so that line numbers in the switch's messages still fit."""
    out, moves = [], False
    for line in open(path, "rb").read().splitlines():
        key = line.split(b"=")[0].strip().decode("ascii", "replace")
        if key in OWN_KEYS and not with_address or key == "pw" and not with_password:
            line = b""
        elif key in OWN_KEYS[1:]:
            moves = True
        out.append(line)
    text = b"\n".join(out) + b"\n"
    if not any(ln.strip() and not ln.strip().startswith(b"#") for ln in out):
        raise SystemExit("%s: nothing to load" % path)
    return text, moves


# -------------------------------------------------------------------- main

def expand(words):
    out = []
    for w in words:
        if w.startswith("@"):
            lines = [ln.split("#")[0].strip() for ln in open(w[1:])]
            out += expand([ln for ln in lines if ln])
            continue
        m = re.fullmatch(r"(\d+\.\d+\.\d+\.)(\d+)-(\d+)", w)
        many = ["%s%d" % (m[1], n) for n in range(int(m[2]), int(m[3]) + 1)] if m else [w]
        for a in many:
            try:
                ipaddress.IPv4Address(a)
            except ValueError:
                raise SystemExit("%s: not an address" % w)
        if not many:
            raise SystemExit("%s: empty range" % w)
        out += [a for a in many if a not in out]
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True, metavar="COMMAND")
    p = {c: sub.add_parser(c) for c in ("status", "update", "export", "load")}
    p["update"].add_argument("file", nargs="+", help=".kfw file(s), then the switches")
    p["export"].add_argument("folder")
    p["load"].add_argument("file")
    p["load"].add_argument("--with-address", action="store_true", help="also load hostname and address")
    p["load"].add_argument("--with-password", action="store_true", help="also load a pw= line")
    p["load"].add_argument("--no-save", action="store_true", help="apply only; lost at the next restart")
    for name, q in p.items():
        if name != "update":
            q.add_argument("switch", nargs="+")
        q.add_argument("--keep-going", action="store_true", help="go on after a switch that fails")
    args = ap.parse_args()

    try:
        if args.cmd == "update":
            kfw = [f for f in args.file if f.lower().endswith(".kfw")]
            args.switch = [f for f in args.file if f not in kfw]
            args.kfw = [read_kfw(f) for f in kfw]
            if not kfw or not args.switch:
                ap.error("update needs a .kfw file and at least one switch")
        elif args.cmd == "load":
            args.settings, args.moves = read_settings(args.file, args.with_address, args.with_password)
        switches = expand(args.switch)
    except OSError as e:
        raise SystemExit(str(e))
    password = os.environ.get("KOJOT_PASSWORD")
    if password is None:
        password = getpass.getpass("Password of the switches: ")

    failed = []
    for i, addr in enumerate(switches):
        try:
            globals()["cmd_" + args.cmd](Switch(addr, password), args)
        except Problem as e:
            print("%s: FAILED: %s" % (addr, e))
            failed.append(addr)
            if not args.keep_going and args.cmd != "status":
                if switches[i + 1:]:
                    print("Stopped. Not done: %s" % " ".join(switches[i + 1:]))
                break
    return 1 if failed else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit("\nstopped")
