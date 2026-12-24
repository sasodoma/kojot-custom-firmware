#!/usr/bin/env python3
"""Print the GitHub release description for a version tag.

    python3 tools/relnotes.py v0.12.0

It is that version's section of CHANGELOG.md plus a short list of the files.
Fails if the tag does not match FW_VERSION_STR in src/sys.h or the changelog
has no section for it, so a release cannot go out under the wrong version.
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

FILES = """
### Which file do I need?

- **First install on a stock switch:** `kojot-flasher-{v}.zip`, for both models. Unpack it and run `kojot-flash.py`.
- **Update a switch that already runs Kojot:** `kojot-f28-{v}-update.kfw` or `kojot-f29-{v}-update.kfw`, on the System tab of its web page.
- **Install by hand:** `kojot-f28-{v}.img` or `kojot-f29-{v}.img` over the network, `kojot-f28-{v}-flash.bin` or `kojot-f29-{v}-flash.bin` over the debug port.
"""


def read(name):
    with open(os.path.join(ROOT, name), encoding="utf-8") as f:
        return f.read()


def main():
    if len(sys.argv) != 2 or not re.fullmatch(r"v\d+\.\d+\.\d+", sys.argv[1]):
        sys.exit("usage: relnotes.py v<version>, for example v0.12.0")
    version = sys.argv[1][1:]

    built = re.search(r'^#define FW_VERSION_STR "([0-9.]+)"$', read("src/sys.h"), re.M).group(1)
    if built != version:
        sys.exit("the tag says %s but src/sys.h says %s" % (version, built))

    m = re.search(r"^## %s\n(.*?)(?=^## |\Z)" % re.escape(version), read("CHANGELOG.md"), re.M | re.S)
    if not m or not m.group(1).strip():
        sys.exit("CHANGELOG.md has no section '## %s'" % version)
    print(m.group(1).strip())
    print(FILES.format(v=version).rstrip())


if __name__ == "__main__":
    main()
