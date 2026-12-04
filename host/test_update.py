#!/usr/bin/env python3
"""Tests the self-update: src/autoupdate.c (run on the PC with curl as the
network), src/sha256.c, tools/publish.py and tools/update_server.py.

    cc -o host/build/upd_test host/upd_test.c src/autoupdate.c src/sha256.c   (host/build_update_test.sh)
    python3 host/test_update.py
"""
import hashlib
import hmac
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
TEST = os.path.join(HERE, "build", "upd_test")
PUBLISH = os.path.join(ROOT, "tools", "publish.py")
SERVER = os.path.join(ROOT, "tools", "update_server.py")

passed = failed = 0


def check(name, cond, detail=""):
    global passed, failed
    if cond:
        passed += 1
        print(f"  ok    {name}")
    else:
        failed += 1
        print(f"  FAIL  {name} {detail}")


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def app_bytes(tag, size=5000):
    return b"AURC" + hashlib.sha256(tag.encode()).digest() * (size // 32)


def publish(dist, binfile, name, build, keyfile):
    return subprocess.run([sys.executable, PUBLISH, binfile, name, build, "--dist", dist, "--key-file", keyfile],
                          capture_output=True, text=True)


def run_check(base, name, build, binpath, key):
    r = subprocess.run([TEST, "check", base, name, build, binpath, key], capture_output=True, text=True, timeout=60)
    res = msg = None
    for l in r.stdout.splitlines():
        if l.startswith("RESULT "):
            res = int(l.split()[1])
        elif l.startswith("MSG "):
            msg = l[4:]
    return res, msg


CURRENT, UPDATED, FAILED = 0, 1, 2


def http(port, path, headers=()):
    """Raw HTTP/1.0-style request; returns (status, headers dict, body)."""
    s = socket.create_connection(("127.0.0.1", port), 5)
    req = f"{path}\r\nHost: x\r\n" + "".join(h + "\r\n" for h in headers) + "Connection: close\r\n\r\n"
    s.sendall(req.encode())
    data = b""
    while True:
        c = s.recv(65536)
        if not c:
            break
        data += c
    s.close()
    head, _, body = data.partition(b"\r\n\r\n")
    lines = head.decode().split("\r\n")
    status = int(lines[0].split()[1])
    h = {l.split(":", 1)[0].lower(): l.split(":", 1)[1].strip() for l in lines[1:] if ":" in l}
    return status, h, body


def main():
    tmp = tempfile.mkdtemp(prefix="updtest_")
    try:
        # ---------------------------------------------------------- SHA / HMAC
        print("sha256 / hmac-sha256 against Python")
        ok = True
        for n in (0, 1, 55, 56, 57, 63, 64, 65, 119, 120, 121, 128, 1000, 70001):
            p = os.path.join(tmp, f"f{n}")
            data = os.urandom(n)
            open(p, "wb").write(data)
            a = subprocess.run([TEST, "sha256", p], capture_output=True, text=True).stdout.strip()
            b = subprocess.run([TEST, "hmac", "secretkey", "20260101000000", p], capture_output=True, text=True).stdout.strip()
            want_h = hashlib.sha256(data).hexdigest()
            want_m = hmac.new(b"secretkey", b"20260101000000\n" + data, hashlib.sha256).hexdigest()
            if a != want_h or b != want_m:
                ok = False
                print("   mismatch at", n, a == want_h, b == want_m)
        check("sha256 and hmac match hashlib for 14 sizes", ok)
        long_key = "k" * 100  # longer than the 64-byte block: hashed first
        p = os.path.join(tmp, "lk")
        open(p, "wb").write(b"abc")
        b = subprocess.run([TEST, "hmac", long_key, "20260101000000", p], capture_output=True, text=True).stdout.strip()
        check("hmac with a key longer than a block",
              b == hmac.new(long_key.encode(), b"20260101000000\nabc", hashlib.sha256).hexdigest())

        # ------------------------------------------------------------- server
        dist = os.path.join(tmp, "dist")
        keyfile = os.path.join(tmp, "update.key")
        open(keyfile, "w").write("0123456789abcdef" * 4 + "\n")
        key = "0123456789abcdef" * 4
        newbin = os.path.join(tmp, "new.bin")
        open(newbin, "wb").write(app_bytes("new", 200_000))
        r = publish(dist, newbin, "FTPServer", "20261205031200", keyfile)
        check("publish.py publishes", r.returncode == 0, r.stderr)
        bad = os.path.join(tmp, "bad.bin")
        open(bad, "wb").write(b"NOPE" + b"x" * 100)
        r = publish(dist, bad, "Other", "20261205031200", keyfile)
        check("publish.py refuses a file without the AURC magic", r.returncode != 0)
        r = publish(dist, newbin, "FTPServer", "2026", keyfile)
        check("publish.py refuses a bad build id", r.returncode != 0)

        port = free_port()
        srv = subprocess.Popen([sys.executable, SERVER, "--dir", dist, "--port", str(port)],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(50):
            try:
                socket.create_connection(("127.0.0.1", port), 0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        base = f"http://127.0.0.1:{port}"
        size = os.path.getsize(os.path.join(dist, "FTPServer.bin"))

        try:
            print("the server (Range, as the console's downloader asks)")
            st, h, body = http(port, "GET /FTPServer.bin HTTP/1.1")
            check("full file: 200 with Content-Length", st == 200 and int(h["content-length"]) == size and len(body) == size)
            st, h, body = http(port, "GET /FTPServer.bin HTTP/1.1", ["Range: bytes=0-99"])
            check("Range 0-99: 206, Content-Range, 100 bytes",
                  st == 206 and h["content-range"] == f"bytes 0-99/{size}" and len(body) == 100)
            st, h, body = http(port, "GET /FTPServer.bin HTTP/1.1", ["Range: bytes=0-524287"])
            check("a Range past the end is clamped (the console asks for 512 KB pieces)",
                  st == 206 and h["content-range"] == f"bytes 0-{size - 1}/{size}" and len(body) == size)
            st, h, body = http(port, "GET /FTPServer.bin HTTP/1.1", [f"Range: bytes={size - 10}-"])
            check("open-ended Range", st == 206 and len(body) == 10)
            st, h, body = http(port, "GET /FTPServer.bin HTTP/1.1", ["Range: bytes=-25"])
            check("suffix Range", st == 206 and len(body) == 25)
            st, h, body = http(port, "GET /FTPServer.bin HTTP/1.1", [f"Range: bytes={size}-{size + 10}"])
            check("Range beyond the file: 416", st == 416 and h["content-range"] == f"bytes */{size}")
            st, h, body = http(port, "HEAD /FTPServer.bin HTTP/1.1")
            check("HEAD has the length and no body", st == 200 and int(h["content-length"]) == size and body == b"")
            st, h, body = http(port, "GET /nope.bin HTTP/1.1")
            check("missing file: 404", st == 404)
            for evil in ("/../update.key", "/%2e%2e/update.key", "/..%2fupdate.key", "//etc/passwd", "/.hidden"):
                st, h, body = http(port, f"GET {evil} HTTP/1.1")
                check(f"no way out of the folder: {evil}", st == 404 and b"0123" not in body)
            st, h, body = http(port, "GET /manifest.txt HTTP/1.1")
            check("manifest is plain text", st == 200 and h["content-type"].startswith("text/plain") and b"FTPServer 20261205031200" in body)
            # reassemble in pieces, as the console does
            got = b""
            while len(got) < size:
                st, h, body = http(port, "GET /FTPServer.bin HTTP/1.1", [f"Range: bytes={len(got)}-{len(got) + 65535}"])
                got += body
            check("reassembled from 64 KB pieces", got == open(os.path.join(dist, "FTPServer.bin"), "rb").read())

            # ------------------------------------------------------ the update
            print("the update logic")
            card = os.path.join(tmp, "card")
            os.makedirs(card)
            binpath = os.path.join(card, "FTPServer.bin")
            old = app_bytes("old", 1000)

            def reset():
                for f in os.listdir(card):
                    os.unlink(os.path.join(card, f))
                open(binpath, "wb").write(old)

            reset()
            res, msg = run_check(base, "FTPServer", "20261205031200", binpath, key)
            check("same build: nothing to do", res == CURRENT and open(binpath, "rb").read() == old, msg)

            res, msg = run_check(base, "FTPServer", "20261206000000", binpath, key)
            check("server older: nothing to do", res == CURRENT and open(binpath, "rb").read() == old, msg)

            res, msg = run_check(base, "Nothing", "20260101000000", binpath, key)
            check("not in the manifest: nothing to do", res == CURRENT, msg)

            res, msg = run_check(base, "FTPServer", "20260101000000", binpath, key)
            new = open(os.path.join(dist, "FTPServer.bin"), "rb").read()
            check("newer build: updated", res == UPDATED, msg)
            check("the app file is now the new build", open(binpath, "rb").read() == new)
            check("the old one is kept as .bak", open(binpath + ".bak", "rb").read() == old)
            check("no .new left behind", not os.path.exists(binpath + ".new"))

            # tampered download: same size, different content
            reset()
            good = open(os.path.join(dist, "FTPServer.bin"), "rb").read()
            tampered = bytearray(good)
            tampered[1000] ^= 0xFF
            open(os.path.join(dist, "FTPServer.bin"), "wb").write(bytes(tampered))
            res, msg = run_check(base, "FTPServer", "20260101000000", binpath, key)
            check("tampered download refused (checksum)", res == FAILED and "checksum" in msg, msg)
            check("... and the app is untouched", open(binpath, "rb").read() == old and not os.path.exists(binpath + ".new"))
            open(os.path.join(dist, "FTPServer.bin"), "wb").write(good)

            # forged: CRC fixed up, but no way to make the signature
            import zlib
            reset()
            forged = b"AURC" + b"evil" * 1000
            man = open(os.path.join(dist, "manifest.txt")).read()
            lines = [l for l in man.splitlines() if not l.startswith("FTPServer")]
            lines.append("FTPServer 20261205031200 %d %08x %s" % (len(forged), zlib.crc32(forged) & 0xFFFFFFFF,
                                                                 hmac.new(b"wrongkey", b"20261205031200\n" + forged, hashlib.sha256).hexdigest()))
            open(os.path.join(dist, "manifest.txt"), "w").write("\n".join(lines) + "\n")
            open(os.path.join(dist, "FTPServer.bin"), "wb").write(forged)
            res, msg = run_check(base, "FTPServer", "20260101000000", binpath, key)
            check("forged build with a wrong-key signature refused", res == FAILED and "signature" in msg, msg)
            check("... app untouched", open(binpath, "rb").read() == old)

            # unsigned manifest line
            lines[-1] = "FTPServer 20261205031200 %d %08x" % (len(forged), zlib.crc32(forged) & 0xFFFFFFFF)
            open(os.path.join(dist, "manifest.txt"), "w").write("\n".join(lines) + "\n")
            res, msg = run_check(base, "FTPServer", "20260101000000", binpath, key)
            check("unsigned update refused when a key is set", res == FAILED and "not signed" in msg, msg)
            # ... but an app built without a key does not check (development convenience)
            res, msg = run_check(base, "FTPServer", "20260101000000", binpath, "")
            check("with no key configured nothing is verified (documented)", res == UPDATED, msg)

            # not an app
            reset()
            junk = b"JUNK" + b"z" * 500
            lines[-1] = "FTPServer 20261205031200 %d %08x" % (len(junk), zlib.crc32(junk) & 0xFFFFFFFF)
            open(os.path.join(dist, "manifest.txt"), "w").write("\n".join(lines) + "\n")
            open(os.path.join(dist, "FTPServer.bin"), "wb").write(junk)
            res, msg = run_check(base, "FTPServer", "20260101000000", binpath, "")
            check("a download that is not an AURC app refused", res == FAILED and "AuroraOS" in msg, msg)
            check("... app untouched", open(binpath, "rb").read() == old)

            # wrong size in the manifest
            lines[-1] = "FTPServer 20261205031200 %d %08x" % (len(junk) + 5, zlib.crc32(junk) & 0xFFFFFFFF)
            open(os.path.join(dist, "manifest.txt"), "w").write("\n".join(lines) + "\n")
            res, msg = run_check(base, "FTPServer", "20260101000000", binpath, "")
            check("size mismatch refused", res == FAILED and "size" in msg, msg)
            check("... app untouched", open(binpath, "rb").read() == old)

            # the app's own file is missing (started from somewhere else): refuse, do not crash
            publish(dist, newbin, "FTPServer", "20261205031200", keyfile)
            os.unlink(binpath)
            res, msg = run_check(base, "FTPServer", "20260101000000", binpath, key)
            check("no app file to replace: fails cleanly", res == FAILED and not os.path.exists(binpath + ".new"), msg)
        finally:
            srv.terminate()
            srv.wait(5)

        print("the server being down")
        t0 = time.time()
        res, msg = run_check(f"http://127.0.0.1:{free_port()}", "FTPServer", "20260101000000", binpath, key)
        check("unreachable server: failure reported, quickly", res == FAILED and time.time() - t0 < 8, f"{msg} {time.time() - t0:.1f}s")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    print(f"\n{passed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    if not os.path.exists(TEST):
        sys.exit("build first: host/build_update_test.sh")
    sys.exit(main())
