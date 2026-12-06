#!/usr/bin/env python3
"""Finds out which download sizes work against the FTP server on the console.

    python3 host/probe_sizes.py 192.168.1.50 aurora 123456 [port] [sizes...]

For each size it uploads a file, downloads it back, and prints whether every
byte arrived, how the data connection ended and how long it took. A failing
size costs about 7 s (the console gives up on unacknowledged data after 6 s).
To change the console's "send window" (the bytes it keeps unacknowledged, 440 by
default) put a line `window=N` in ftpd.ini (0 = no limit) and restart the app:
with no limit, sizes above 442 fail; with the default they pass.

It creates and deletes files named ftpd_probe_<size>.bin in the card's root.
"""
import socket
import sys
import time

DEFAULT_SIZES = [100, 511, 512, 513, 807, 1000, 1024, 1025, 1199, 1200, 1201, 1500, 2048, 4096, 16384, 65536]


class Ctl:
    def __init__(self, host, port):
        # The console listens again a moment after the previous client left, and
        # not at all while it starts up or updates itself: keep trying for a while.
        deadline = time.time() + 45
        shown = False
        while True:
            try:
                self.s = socket.create_connection((host, port), 5)
                break
            except OSError as e:
                if time.time() > deadline:
                    raise SystemExit(f"cannot reach {host}:{port} ({e}). Is FTP Server running on the console?")
                if not shown:
                    print(f"waiting for the FTP server at {host}:{port} ...")
                    shown = True
                time.sleep(1)
        self.s.settimeout(30)
        self.buf = b""

    def line(self):
        while b"\n" not in self.buf:
            d = self.s.recv(4096)
            if not d:
                raise EOFError("control connection closed")
            self.buf += d
        l, self.buf = self.buf.split(b"\n", 1)
        return l.decode(errors="replace").rstrip("\r")

    def resp(self):
        first = self.line()
        if len(first) > 3 and first[3] == "-":
            while True:
                l = self.line()
                if l.startswith(first[:3] + " "):
                    break
        return first

    def cmd(self, c):
        self.s.sendall(c.encode() + b"\r\n")
        return self.resp()


def pasv(ctl):
    r = ctl.cmd("PASV")
    if not r.startswith("227"):
        raise RuntimeError(r)
    n = r[r.index("(") + 1:r.index(")")].split(",")
    return ".".join(n[:4]), int(n[4]) * 256 + int(n[5])


def upload(ctl, name, body):
    h, p = pasv(ctl)
    d = socket.create_connection((h, p), 10)
    ctl.s.sendall(f"STOR {name}\r\n".encode())
    r = ctl.resp()
    if not r.startswith("150"):
        d.close()
        return False, r
    d.sendall(body)
    d.shutdown(socket.SHUT_WR)
    d.settimeout(15)
    try:
        d.recv(10)
    except (ConnectionResetError, socket.timeout):
        pass
    d.close()
    return True, ctl.resp()


def download(ctl, name, want):
    h, p = pasv(ctl)
    d = socket.create_connection((h, p), 10)
    ctl.s.sendall(f"RETR {name}\r\n".encode())
    r = ctl.resp()
    if not r.startswith("150"):
        d.close()
        return None, r, 0.0
    t0 = time.time()
    got = b""
    d.settimeout(15)
    how = "clean EOF"
    try:
        while True:
            c = d.recv(65536)
            if not c:
                break
            got += c
    except ConnectionResetError:
        how = "RESET (RST)"
    except socket.timeout:
        how = "TIMEOUT"
    secs = time.time() - t0
    d.close()
    try:
        r2 = ctl.resp()
    except Exception as e:  # noqa: BLE001
        r2 = f"no reply ({e})"
    return got, f"{how}; {r2[:3]}", secs


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    host, user, pw = sys.argv[1:4]
    rest = sys.argv[4:]
    port = 21
    if rest and rest[0].isdigit() and int(rest[0]) > 1000:
        port = int(rest.pop(0))
    sizes = [int(x) for x in rest] or DEFAULT_SIZES

    ctl = Ctl(host, port)
    print("banner:", ctl.resp())
    ctl.cmd("USER " + user)
    print("login:", ctl.cmd("PASS " + pw))
    ctl.cmd("TYPE I")
    print(f"{'size':>7}  {'result':<10} {'received':>9}  speed")
    for size in sizes:
        name = f"/ftpd_probe_{size}.bin"
        body = bytes((i * 7 + size) & 255 for i in range(size))
        t_up = time.time()
        ok, r = upload(ctl, name, body)
        t_up = time.time() - t_up
        if not ok:
            print(f"{size:>7}  upload failed: {r}")
            continue
        got, how, secs = download(ctl, name, size)
        if got is None:
            print(f"{size:>7}  download refused: {how}")
        else:
            verdict = "OK" if got == body else ("SHORT" if len(got) < size else "WRONG")
            kbs = len(got) / 1024 / secs if secs > 0.05 else 0
            kbs_up = size / 1024 / t_up if t_up > 0.05 else 0
            print(f"{size:>7}  {verdict:<10} {len(got):>9}  down {secs:5.2f}s ({kbs:4.0f} KB/s)  up {t_up:5.2f}s ({kbs_up:4.0f} KB/s)  {how}")
        ctl.cmd("DELE " + name)
    print("QUIT:", ctl.cmd("QUIT"))


if __name__ == "__main__":
    main()
