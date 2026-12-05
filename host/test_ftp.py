#!/usr/bin/env python3
"""Tests the FTP engine (src/ftp.c) on a PC with real FTP clients.

    cc ... -o build/ftpd_host     (see host/build_host.sh)
    python3 host/test_ftp.py

Runs the host build against a scratch folder and drives it with Python's
ftplib (passive and active mode) and with curl.
"""
import ftplib
import hashlib
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
BIN = os.environ.get("FTPD_BIN", os.path.join(HERE, "build", "ftpd_host"))
IDLE = float(os.environ.get("TEST_IDLE_S", "0"))
USER, PASS = "aurora", "secret"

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


class Server:
    def __init__(self, root, *extra):
        self.port = free_port()
        self.root = root
        self.log_path = tempfile.mktemp(prefix="ftpd_log_")
        self.log = open(self.log_path, "wb")
        self.proc = subprocess.Popen(
            [BIN, root, str(self.port), USER, PASS, *extra],
            stderr=self.log, stdout=subprocess.DEVNULL)
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", self.port), 0.2).close()
                break
            except OSError:
                time.sleep(0.05)
        # the probe connection above used up the first listen; give the
        # server a moment to listen again
        time.sleep(0.5)

    def stop(self):
        self.proc.terminate()
        try:
            self.proc.wait(5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
        self.log.close()
        text = self.log_text()
        try:
            os.unlink(self.log_path)
        except OSError:
            pass
        return text

    def log_text(self):
        with open(self.log_path, "rb") as fh:  # its own handle: the server keeps writing through the other
            return fh.read().decode(errors="replace")

    def ftp(self, passive=True, login=True, timeout=15):
        f = ftplib.FTP()
        # The server listens again only after the previous session's channels
        # are fully closed (slow on the console), so a refused connection is
        # retried for a few seconds, as a real client would.
        deadline = time.time() + 10
        while True:
            try:
                f.connect("127.0.0.1", self.port, timeout=timeout)
                break
            except ConnectionRefusedError:
                if time.time() > deadline:
                    raise
                time.sleep(0.2)
        f.set_pasv(passive)
        if login:
            f.login(USER, PASS)
        return f


def digest(b):
    return hashlib.sha256(b).hexdigest()


def run():
    root = tempfile.mkdtemp(prefix="ftproot_")
    outside = tempfile.mkdtemp(prefix="ftpoutside_")
    with open(os.path.join(outside, "secret.txt"), "w") as f:
        f.write("do not serve")
    # the root sits *inside* a folder that has a sibling secret.txt; names
    # that climb out must stay inside the root
    srv = Server(root)
    try:
        print("login")
        f = srv.ftp(login=False)
        check("banner", f.getwelcome().startswith("220"))
        try:
            f.pwd()
            check("commands need a login", False)
        except ftplib.error_perm as e:
            check("commands need a login", str(e).startswith("530"), str(e))
        try:
            f.login(USER, "wrong")
            check("wrong password refused", False)
        except ftplib.error_perm as e:
            check("wrong password refused", str(e).startswith("530"), str(e))
        f.login(USER, PASS)
        check("login ok", True)
        check("pwd is /", f.pwd() == "/")

        if IDLE:
            print(f"idle for {IDLE:g} s (the simulated core drops a channel not kept alive)")
            time.sleep(IDLE)
            check("control connection survives idling", f.pwd() == "/")
            host, port = ftplib.parse227(f.sendcmd("PASV"))
            time.sleep(IDLE)  # a passive listener nobody has used yet
            d = socket.create_connection((host, port), 5)
            f.putcmd("NLST")
            check("passive listener survives idling", f.getresp().startswith("150"))
            while d.recv(4096):
                pass
            d.close()
            check("listing after idling completes", f.getresp().startswith("226"))

        print("a second client")
        t0 = time.time()
        s2 = socket.create_connection(("127.0.0.1", srv.port), 5)
        s2.settimeout(5)
        greeting = s2.recv(200).decode(errors="replace")
        check("a second connection is answered with 421 at once",
              greeting.startswith("421") and time.time() - t0 < 2, greeting.strip())
        s2.close()
        ok2 = True
        for i in range(3):  # and again: the listener comes back each time (a moment after the last one closed)
            s3 = None
            for _ in range(30):
                try:
                    s3 = socket.create_connection(("127.0.0.1", srv.port), 5)
                    break
                except ConnectionRefusedError:
                    time.sleep(0.1)
            ok2 = s3 is not None
            if not ok2:
                break
            s3.settimeout(5)
            ok2 = s3.recv(200).startswith(b"421")
            s3.close()
            if not ok2:
                break
        check("... every time", ok2)
        check("the first session is unharmed", f.pwd() == "/")

        print("directories")
        f.mkd("docs")
        f.cwd("docs")
        check("cwd + pwd", f.pwd() == "/docs")
        f.cwd("..")
        check("cdup", f.pwd() == "/")
        check("mkd made a real folder", os.path.isdir(os.path.join(root, "docs")))
        try:
            f.cwd("nope")
            check("cwd to missing folder fails", False)
        except ftplib.error_perm:
            check("cwd to missing folder fails", True)

        print("upload and download (passive)")
        data = os.urandom(3 * 1024 * 1024 + 123)
        import io
        f.storbinary("STOR docs/big.bin", io.BytesIO(data))
        with open(os.path.join(root, "docs", "big.bin"), "rb") as fh:
            check("3 MB upload is identical", digest(fh.read()) == digest(data))
        buf = io.BytesIO()
        f.retrbinary("RETR docs/big.bin", buf.write)
        check("3 MB download is identical", digest(buf.getvalue()) == digest(data))
        check("size", f.size("docs/big.bin") == len(data))
        mdtm = f.sendcmd("MDTM docs/big.bin")
        check("mdtm", mdtm.startswith("213 ") and len(mdtm.split()[1]) == 14, mdtm)

        f.storbinary("STOR empty.txt", io.BytesIO(b""))
        check("empty upload", os.path.getsize(os.path.join(root, "empty.txt")) == 0)
        buf = io.BytesIO()
        f.retrbinary("RETR empty.txt", buf.write)
        check("empty download", buf.getvalue() == b"")

        print("listings")
        names = f.nlst("docs")
        check("nlst", names == ["big.bin"], str(names))
        lines = []
        f.retrlines("LIST docs", lines.append)
        check("list line", len(lines) == 1 and lines[0].startswith("-rw") and
              lines[0].endswith("big.bin") and str(len(data)) in lines[0], str(lines))
        entries = dict(f.mlsd("docs", facts=["type", "size"]))
        check("mlsd", entries.get("big.bin", {}).get("size") == str(len(data)), str(entries))
        lines = []
        f.retrlines("LIST -al", lines.append)
        check("list -al lists the current folder", any(l.endswith("docs") and l.startswith("d") for l in lines), str(lines))

        print("rename / delete")
        f.rename("docs/big.bin", "docs/renamed.bin")
        check("rename", os.path.exists(os.path.join(root, "docs", "renamed.bin")))
        f.delete("docs/renamed.bin")
        check("delete", not os.path.exists(os.path.join(root, "docs", "renamed.bin")))
        f.rmd("docs")
        check("rmd", not os.path.exists(os.path.join(root, "docs")))
        try:
            f.delete("missing.txt")
            check("delete missing fails", False)
        except ftplib.error_perm:
            check("delete missing fails", True)

        print("what the console's screen is told (activity records)")
        before = srv.log_text()
        f.mkd("act")
        f.rename("act", "act2")
        f.mkd("sub")
        f.rename("act2", "sub/act2")                      # moved to another folder
        f.storbinary("STOR a.txt", io.BytesIO(b"x"))
        f.rename("a.txt", "b.txt")
        f.rename("b.txt", "\u65e5\u672c\u8a9e.txt")      # a non-ASCII name
        f.delete("\u65e5\u672c\u8a9e.txt")
        f.rmd("sub/act2")
        try:
            f.delete("does-not-exist.txt")
        except ftplib.error_perm:
            pass
        try:
            f.rmd("sub/nope")
        except ftplib.error_perm:
            pass
        acts = [l.split("activity ", 1)[1] for l in srv.log_text()[len(before):].splitlines() if "activity " in l]
        want = ["3 act/", "5 act \u00bb act2/", "3 sub/", "6 act2 \u00bb /sub/act2/", "5 a.txt \u00bb b.txt",
                "5 b.txt \u00bb \u65e5\u672c\u8a9e.txt", "4 \u65e5\u672c\u8a9e.txt", "4 act2/"]
        check("create / rename / move / delete / rmdir are recorded, in order", acts == want, str(acts))
        check("failed deletes are not recorded", not any("does-not-exist" in a or "nope" in a for a in acts))
        f.rmd("sub")

        print("resume (REST), APPE")
        payload = os.urandom(500_000)
        f.storbinary("STOR r.bin", io.BytesIO(payload))
        buf = io.BytesIO()
        f.retrbinary("RETR r.bin", buf.write, rest=123_456)
        check("download from an offset", buf.getvalue() == payload[123_456:])
        f.storbinary("STOR r.bin", io.BytesIO(payload[200_000:]), rest=200_000)
        with open(os.path.join(root, "r.bin"), "rb") as fh:
            check("upload from an offset", fh.read() == payload)
        f.storbinary("APPE r.bin", io.BytesIO(b"tail"))
        with open(os.path.join(root, "r.bin"), "rb") as fh:
            check("appe", fh.read() == payload + b"tail")

        print("safety")
        for arg in ("../secret.txt", "../../etc/passwd", "/../../../etc/passwd"):
            try:
                f.retrbinary("RETR " + arg, lambda b: None)
                check(f"RETR {arg} refused", False)
            except ftplib.error_perm:
                check(f"RETR {arg} refused", True)
        f.cwd("/../../..")
        check("cwd above the root stays at /", f.pwd() == "/")
        try:
            f.sendcmd("FROB x")
            check("unknown command", False)
        except ftplib.error_perm as e:
            check("unknown command", str(e).startswith("500"))
        try:
            f.sendcmd("PORT 8,8,8,8,200,200")
            check("PORT to another address refused", False)
        except ftplib.error_perm as e:
            check("PORT to another address refused", str(e).startswith("504"), str(e))
        for bad in ("RMD /", "DELE /", "MKD /", "RNFR /"):
            try:
                f.sendcmd(bad)
                check(f"{bad} refused", False)
            except ftplib.error_perm:
                check(f"{bad} refused", True)

        print("many transfers in a row (channel reuse)")
        ok = True
        for i in range(40):
            body = os.urandom(1000 + i)
            f.storbinary(f"STOR m{i}.bin", io.BytesIO(body))
            buf = io.BytesIO()
            f.retrbinary(f"RETR m{i}.bin", buf.write)
            if buf.getvalue() != body:
                ok = False
                break
        check("40 uploads + 40 downloads", ok)
        names = f.nlst()
        check("nlst after many files", len([n for n in names if n.startswith("m")]) == 40)

        print("active mode (PORT)")
        f.set_pasv(False)
        body = os.urandom(300_000)
        f.storbinary("STOR active.bin", io.BytesIO(body))
        buf = io.BytesIO()
        f.retrbinary("RETR active.bin", buf.write)
        check("active upload + download", buf.getvalue() == body)
        lines = []
        f.retrlines("LIST", lines.append)
        check("active LIST", any(l.endswith("active.bin") for l in lines))
        f.set_pasv(True)

        print("abort in the middle of a download")
        f.storbinary("STOR abort.bin", io.BytesIO(os.urandom(4 * 1024 * 1024)))
        host, port = ftplib.parse227(f.sendcmd("PASV"))
        f.putcmd("RETR abort.bin")
        d = socket.create_connection((host, port), 5)
        got = d.recv(1000)
        d.close()
        resp = f.getresp()  # 150
        check("150 for the aborted download", resp.startswith("150"), resp)
        try:
            resp = f.getresp()
        except ftplib.error_temp as e:  # ftplib raises for 4xx
            resp = str(e)
        check("426 after the client hung up", resp.startswith("426"), resp)
        buf = io.BytesIO()
        f.retrbinary("RETR active.bin", buf.write)
        check("server still works after an abort", len(buf.getvalue()) == 300_000)

        print("big directory")
        os.makedirs(os.path.join(root, "many"))
        for i in range(1500):
            open(os.path.join(root, "many", f"file_{i:04d}.txt"), "w").close()
        names = f.nlst("many")
        check("nlst of 1500 files", len(names) == 1500, str(len(names)))
        lines = []
        f.retrlines("LIST many", lines.append)
        check("LIST of 1500 files", len(lines) == 1500, str(len(lines)))

        print("quit and come back")
        f.quit()
        time.sleep(0.5)
        f2 = srv.ftp()
        check("a second session works", f2.pwd() == "/")
        f2.quit()

        print("curl (EPSV by default)")
        time.sleep(0.5)
        url = f"ftp://{USER}:{PASS}@127.0.0.1:{srv.port}/r.bin"
        out = subprocess.run(["curl", "-s", "--retry", "10", "--retry-connrefused", "--retry-delay", "1", "--max-time", "30", url], capture_output=True)
        check("curl download", out.stdout == payload + b"tail", f"rc={out.returncode}")
        time.sleep(0.5)
        up = os.urandom(70_000)
        tmp = os.path.join(root, "..", os.path.basename(root) + "_up.bin")
        with open(tmp, "wb") as fh:
            fh.write(up)
        r = subprocess.run(["curl", "-s", "--retry", "10", "--retry-connrefused", "--retry-delay", "1", "--max-time", "30", "-T", tmp,
                            f"ftp://{USER}:{PASS}@127.0.0.1:{srv.port}/curl_up.bin"])
        os.unlink(tmp)
        with open(os.path.join(root, "curl_up.bin"), "rb") as fh:
            check("curl upload", fh.read() == up, f"rc={r.returncode}")
        time.sleep(0.5)
        r = subprocess.run(["curl", "-s", "--retry", "10", "--retry-connrefused", "--retry-delay", "1", "--max-time", "30", "--ftp-method", "nocwd",
                            f"ftp://{USER}:{PASS}@127.0.0.1:{srv.port}/"], capture_output=True)
        check("curl directory listing", b"curl_up.bin" in r.stdout, r.stdout[:200].decode(errors="replace"))
    finally:
        log = srv.stop()
        if sys.exc_info()[0] is not None:
            print("--- server log (tail) ---")
            print("\n".join(log.splitlines()[-40:]))
        shutil.rmtree(root, ignore_errors=True)
        shutil.rmtree(outside, ignore_errors=True)

    print("read-only server")
    root = tempfile.mkdtemp(prefix="ftproot_ro_")
    open(os.path.join(root, "a.txt"), "w").write("hello")
    srv = Server(root, "--readonly")
    try:
        f = srv.ftp()
        buf = io.BytesIO()
        f.retrbinary("RETR a.txt", buf.write)
        check("read works", buf.getvalue() == b"hello")
        for cmd in ("MKD x", "DELE a.txt", "RMD x", "RNFR a.txt"):
            try:
                f.sendcmd(cmd)
                check(f"{cmd} refused", False)
            except ftplib.error_perm as e:
                check(f"{cmd} refused", str(e).startswith("550"), str(e))
        try:
            f.storbinary("STOR b.txt", io.BytesIO(b"x"))
            check("STOR refused", False)
        except ftplib.error_perm:
            check("STOR refused", True)
        check("nothing was written", os.listdir(root) == ["a.txt"])
        f.quit()
    finally:
        srv.stop()
        shutil.rmtree(root, ignore_errors=True)

    print("password lockout")
    root = tempfile.mkdtemp(prefix="ftproot_lock_")
    srv = Server(root)
    try:
        f = srv.ftp(login=False)
        refused = 0
        for _ in range(3):
            try:
                f.login(USER, "bad")
            except ftplib.error_perm:
                refused += 1
            except (EOFError, ConnectionError, OSError):
                break
        check("3 wrong passwords refused", refused == 3, str(refused))
        time.sleep(1.5)
        try:
            f.pwd()
            check("connection dropped after 3 failures", False)
        except (EOFError, ConnectionError, OSError, ftplib.error_temp, ftplib.error_perm):
            check("connection dropped after 3 failures", True)
    finally:
        srv.stop()
        shutil.rmtree(root, ignore_errors=True)

    print(f"\n{passed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    if not os.path.exists(BIN):
        sys.exit(f"build the host server first: {BIN} not found (run host/build_host.sh)")
    sys.exit(run())
