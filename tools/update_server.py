#!/usr/bin/env python3
"""A tiny HTTP server for the console's self-update: serves the files in dist/.

    update_server.py [--dir dist] [--port 8000]

What the console needs: Content-Length on every reply, and Range requests
("Range: bytes=0-524287" answered with 206 and Content-Range), which its
downloader uses. Python's own http.server has no Range support, hence this.
Only files directly inside the folder are served. Every request is printed, so
you can watch the console check in.
"""
import argparse
import os
import re
import socket
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


def local_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("192.0.2.1", 9))  # no packet is sent; this picks the outgoing interface
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


class Handler(BaseHTTPRequestHandler):
    server_version = "AuroraUpdate/1"
    protocol_version = "HTTP/1.1"
    root = "."

    def log_message(self, fmt, *args):
        sys.stdout.write("%s  %s  %s\n" % (self.log_date_time_string(), self.client_address[0], fmt % args))
        sys.stdout.flush()

    def _target(self):
        name = self.path.split("?", 1)[0].lstrip("/")
        if not name or "/" in name or "\\" in name or name.startswith("."):
            return None
        p = os.path.join(self.root, name)
        return p if os.path.isfile(p) else None

    def _send(self, head_only):
        p = self._target()
        if p is None:
            body = b"not found\n"
            self.send_response(404)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            if not head_only:
                self.wfile.write(body)
            return
        size = os.path.getsize(p)
        start, end, status = 0, size - 1, 200
        rng = self.headers.get("Range")
        if rng:
            m = re.fullmatch(r"bytes=(\d*)-(\d*)", rng.strip())
            if m and (m.group(1) or m.group(2)):
                if m.group(1):
                    start = int(m.group(1))
                    end = int(m.group(2)) if m.group(2) else size - 1
                else:  # the last N bytes
                    start = max(0, size - int(m.group(2)))
                end = min(end, size - 1)
                if start >= size or start > end:
                    self.send_response(416)
                    self.send_header("Content-Range", "bytes */%d" % size)
                    self.send_header("Content-Length", "0")
                    self.send_header("Connection", "close")
                    self.end_headers()
                    return
                status = 206
        length = end - start + 1 if size else 0
        self.send_response(status)
        ctype = "text/plain" if p.endswith(".txt") else "application/octet-stream"
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(length))
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Cache-Control", "no-store")
        if status == 206:
            self.send_header("Content-Range", "bytes %d-%d/%d" % (start, end, size))
        self.send_header("Connection", "close")
        self.end_headers()
        if head_only or not length:
            return
        with open(p, "rb") as f:
            f.seek(start)
            left = length
            while left:
                chunk = f.read(min(65536, left))
                if not chunk:
                    break
                self.wfile.write(chunk)
                left -= len(chunk)

    def do_GET(self):
        self._send(False)

    def do_HEAD(self):
        self._send(True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dir", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "dist"))
    ap.add_argument("--port", type=int, default=8000)
    a = ap.parse_args()
    os.makedirs(a.dir, exist_ok=True)
    Handler.root = os.path.abspath(a.dir)
    srv = ThreadingHTTPServer(("0.0.0.0", a.port), Handler)
    print("Serving %s" % Handler.root)
    print("The console reaches it at  http://%s:%d/" % (local_ip(), a.port))
    print("(Ctrl-C to stop)")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        print("\nstopped")


if __name__ == "__main__":
    main()
