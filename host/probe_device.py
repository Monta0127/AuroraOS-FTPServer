#!/usr/bin/env python3
"""Probes the FTP server running on the console and says what the DATA
connection does, with timings, from the client's side.

    python3 host/probe_device.py 192.168.1.50 aurora 123456 [port]

(use the address, user and password shown on the console's top screen).

For each of MLSD, LIST, NLST and a small RETR / STOR it prints how many bytes
arrived and how the data connection ended: a clean EOF (FIN), or a reset.
Needs only Python 3. It creates and deletes one small file, ftpd_probe.txt, in
the card's root folder.
"""
import socket
import sys
import time


def now():
    return time.time()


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
        self.s.settimeout(20)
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
        out = [first]
        if len(first) > 3 and first[3] == "-":
            code = first[:3]
            while True:
                l = self.line()
                out.append(l)
                if l.startswith(code + " "):
                    break
        return "\n".join(out)

    def cmd(self, c):
        self.s.sendall(c.encode() + b"\r\n")
        return self.resp()


def pasv(ctl):
    r = ctl.cmd("PASV")
    if not r.startswith("227"):
        raise RuntimeError(r)
    nums = r[r.index("(") + 1:r.index(")")].split(",")
    return ".".join(nums[:4]), int(nums[4]) * 256 + int(nums[5])


def read_data(d, label):
    """Reads until EOF or an error; returns (bytes, how, seconds)."""
    t0 = now()
    got = b""
    d.settimeout(15)
    try:
        while True:
            chunk = d.recv(65536)
            if not chunk:
                return got, "clean EOF (FIN)", now() - t0
            got += chunk
    except ConnectionResetError:
        return got, "RESET by the console (RST)", now() - t0
    except socket.timeout:
        return got, "TIMEOUT (nothing for 15 s)", now() - t0
    except OSError as e:
        return got, f"error {e}", now() - t0


def transfer(ctl, host, label, command, upload=None):
    print(f"\n--- {label}: {command}")
    ctl.cmd("TYPE I")
    h, p = pasv(ctl)
    t0 = now()
    d = socket.create_connection((h, p), 10)
    print(f"  data connected to {h}:{p} in {now() - t0:.2f} s")
    ctl.s.sendall(command.encode() + b"\r\n")
    r1 = ctl.resp()
    print(f"  control: {r1.splitlines()[0]}")
    if not r1.startswith("150") and not r1.startswith("125"):
        d.close()
        return None
    if upload is not None:
        d.sendall(upload)
        d.shutdown(socket.SHUT_WR)
        d.settimeout(15)
        how = "sent %d bytes, then FIN" % len(upload)
        try:
            tail = d.recv(10)
            if tail:
                how += ", received unexpected data"
            else:
                how += "; console closed cleanly"
        except ConnectionResetError:
            how += "; console RESET the connection"
        except socket.timeout:
            how += "; console did not close within 15 s"
        got = b""
        secs = now() - t0
    else:
        got, how, secs = read_data(d, label)
    d.close()
    print(f"  data: {len(got)} bytes, ended with {how} after {secs:.2f} s")
    try:
        ctl.s.settimeout(20)
        r2 = ctl.resp()
        print(f"  control: {r2.splitlines()[0]}")
    except Exception as e:  # noqa: BLE001
        print(f"  control: no final reply ({e})")
        r2 = ""
    return got, how, r2


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    host, user, pw = sys.argv[1:4]
    port = int(sys.argv[4]) if len(sys.argv) > 4 else 21
    ctl = Ctl(host, port)
    print("banner:", ctl.resp())
    print("USER:", ctl.cmd("USER " + user))
    print("PASS:", ctl.cmd("PASS " + pw).splitlines()[0])
    for label, c in (("MLSD of /", "MLSD /"), ("LIST of /", "LIST /"), ("NLST of /", "NLST /")):
        r = transfer(ctl, host, label, c)
        if r and r[0]:
            first = r[0].decode(errors="replace").splitlines()[:3]
            print("  first lines:", first)

    body = (b"AuroraOS FTP probe 0123456789\n" * 40)
    transfer(ctl, host, "upload " + str(len(body)) + " bytes", "STOR /ftpd_probe.txt", upload=body)
    r = transfer(ctl, host, "download it back", "RETR /ftpd_probe.txt")
    if r:
        print("  content matches:", r[0] == body)
    print("DELE:", ctl.cmd("DELE /ftpd_probe.txt").splitlines()[0])
    print("QUIT:", ctl.cmd("QUIT").splitlines()[0])
    print("\nDone. Send this whole output back, and the file ftpd.log from")
    print("SD:/Aurora/Apps/C/FTPServer/ (download it with FTP, or look at the console's Log).")


if __name__ == "__main__":
    main()
