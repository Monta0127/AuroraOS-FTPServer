#!/usr/bin/env python3
"""Puts a built app where the update server serves it.

    publish.py APP.bin NAME BUILD [--dist DIR] [--key-file FILE]

Copies APP.bin to DIR/NAME.bin and adds (or replaces) the line for NAME in
DIR/manifest.txt:

    NAME BUILD SIZE CRC32 SIGNATURE

SIGNATURE is HMAC-SHA-256 keyed with the contents of the key file, over
"BUILD\\n" followed by the .bin: the console only installs an update whose
signature it can reproduce with the same key (baked into the app at build time).
"""
import argparse
import hmac
import hashlib
import os
import sys
import tempfile
import zlib


def atomic_write(path, data):
    d = os.path.dirname(os.path.abspath(path))
    fd, tmp = tempfile.mkstemp(dir=d, prefix=".tmp_")
    with os.fdopen(fd, "wb") as f:
        f.write(data)
    os.replace(tmp, path)  # a console mid-download never sees a half-written file


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("bin")
    ap.add_argument("name")
    ap.add_argument("build")
    ap.add_argument("--dist", default=os.path.join(os.path.dirname(__file__), "..", "dist"))
    ap.add_argument("--key-file", default=os.path.join(os.path.dirname(__file__), "update.key"))
    a = ap.parse_args()

    if not (a.build.isdigit() and len(a.build) == 14):
        sys.exit("BUILD must be 14 digits (YYYYMMDDHHMMSS): %r" % a.build)
    data = open(a.bin, "rb").read()
    if data[:4] != b"AURC":
        sys.exit("%s is not an AuroraOS C app (no AURC magic)" % a.bin)
    key = open(a.key_file, "rb").read().strip()
    sig = hmac.new(key, a.build.encode() + b"\n" + data, hashlib.sha256).hexdigest()
    crc = zlib.crc32(data) & 0xFFFFFFFF

    os.makedirs(a.dist, exist_ok=True)
    atomic_write(os.path.join(a.dist, a.name + ".bin"), data)

    mpath = os.path.join(a.dist, "manifest.txt")
    lines = {}
    if os.path.exists(mpath):
        for l in open(mpath).read().splitlines():
            if l.strip() and not l.startswith("#"):
                lines[l.split()[0]] = l
    lines[a.name] = "%s %s %d %08x %s" % (a.name, a.build, len(data), crc, sig)
    text = "# NAME BUILD SIZE CRC32 HMAC-SHA256\n" + "\n".join(lines[k] for k in sorted(lines)) + "\n"
    atomic_write(mpath, text.encode())
    print("published %s build %s (%d bytes) -> %s" % (a.name, a.build, len(data), os.path.abspath(a.dist)))


if __name__ == "__main__":
    main()
