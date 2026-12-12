#!/usr/bin/env python3
"""Robot cell screens (Python 3 standard library only).

  QNX telemetry --UDP 5005--> this server --Server-Sent Events--> browser
  browser --POST /cmd--> this server --UDP 5006--> QNX telemetry
  hand detector --POST /camera--> this server --UDP 5007--> QNX vision

Run from WSL/Linux next to the QNX target:
    python3 host/dashboard/server.py
then open http://localhost:8080 in a browser on the same machine.

  /             the cell: can it start, and if not, who is stopping it
  /me           sign in and out, made for a phone
  /engineering  timing, faults and the arm's path

Port 8091 serves /me and nothing that moves or stops the arm. That is the
port to open to phones on the local network (host/tools/phone_relay.py).

Nothing here decides anything. The list of people, the codes and the holds
are kept and checked on the QNX target.
"""
import argparse
import os
import queue
import re
import socket
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))

# Only these commands are forwarded to the target.
ALLOWED = re.compile(
    r"^(ai [0-8]|unsafe [01]|filter [01]|scale (?:[5-9]|[1-9][0-9]|100)|"
    r"estop|resume|rearm(?: [0-9a-f]{8})?|crash|hang (?:[1-9][0-9]{0,3})|reset)$"
)
PEOPLE = re.compile(r"^(?:in|out) [A-Za-z0-9_-]{1,15} [0-9]{4,8}(?: [0-9a-f]{8}){0,2}$")
CAMERA = re.compile(r"^(?:clear|hand|blind) [0-9]{1,18}$")
NOW = re.compile(rb'"t":([0-9]{1,18})[,}]')
FRAME_MAX = 400_000

clients = set()
clients_lock = threading.Lock()
latest = {"t": b"0", "frame": b"", "frame_at": 0.0}


def udp_receiver(bind_ip, port, target):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind((bind_ip, port))
    while True:
        data, peer = sock.recvfrom(65535)
        if peer[0] != target:
            continue      # another QNX machine on the same network
        found = NOW.search(data[:64])
        if found:
            latest["t"] = found.group(1)
        with clients_lock:
            targets = list(clients)
        for q in targets:
            try:
                q.put_nowait(data)
            except queue.Full:
                pass  # slow browser: drop this frame, keep the newest ones flowing


class Handler(BaseHTTPRequestHandler):
    server_version = "Cell/1"
    phone_port = 0
    target = ("172.31.1.246", 5006)
    camera = ("172.31.1.246", 5007)
    cmd_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

    def log_message(self, fmt, *args):
        pass

    def _send(self, code, body, ctype):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _trusted(self):
        """Only our own address, and only from our own page. A name in Host
        that is not ours is another site pointing its name at this machine."""
        host = self.headers.get("Host", "")
        origin = self.headers.get("Origin")
        if re.fullmatch(r"(?:localhost|[0-9]{1,3}(?:\.[0-9]{1,3}){3})(?::[0-9]+)?", host) and (
                not origin or origin == "http://" + host):
            return True
        self._send(403, b"not this way", "text/plain")
        return False

    def do_GET(self):
        if not self._trusted():
            return
        phone = self.server.server_address[1] == self.phone_port
        pages = {"/me": "me.html"}
        if phone:
            pages["/"] = "me.html"
        else:
            pages.update({"/": "index.html", "/engineering": "engineering.html"})
        if self.path in pages:
            with open(os.path.join(HERE, pages[self.path]), "rb") as f:
                self._send(200, f.read(), "text/html; charset=utf-8")
        elif self.path == "/now" and not phone:
            self._send(200, latest["t"], "text/plain")
        elif self.path.split("?")[0] == "/frame" and not phone:
            if time.monotonic() - latest["frame_at"] < 2:
                self._send(200, latest["frame"], "image/jpeg")
            else:
                self._send(404, b"no picture", "text/plain")
        elif self.path == "/events":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            q = queue.Queue(maxsize=8)
            with clients_lock:
                clients.add(q)
            try:
                while True:
                    try:
                        data = q.get(timeout=2.0)
                        self.wfile.write(b"data: " + data + b"\n\n")
                    except queue.Empty:
                        self.wfile.write(b": keepalive\n\n")
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError):
                pass
            finally:
                with clients_lock:
                    clients.discard(q)
        else:
            self._send(404, b"not found", "text/plain")

    def do_POST(self):
        if not self._trusted():
            return
        phone = self.server.server_address[1] == self.phone_port
        try:
            n = int(self.headers.get("Content-Length") or 0)
        except ValueError:
            n = -1
        if self.path == "/frame" and not phone and 0 < n <= FRAME_MAX:
            data = self.rfile.read(n)
            if data[:3] != b"\xff\xd8\xff":
                self._send(400, b"not a JPEG", "text/plain")
                return
            latest["frame"], latest["frame_at"] = data, time.monotonic()
            self._send(200, b"ok", "text/plain")
            return
        if not 0 < n <= 64:
            self._send(400, b"rejected", "text/plain")
            return
        cmd = self.rfile.read(n).decode("ascii", "replace").strip()
        to = None
        if self.path == "/cmd" and not phone and ALLOWED.match(cmd):
            to = self.target
        elif self.path == "/people" and PEOPLE.match(cmd):
            to = self.target
        elif self.path == "/camera" and not phone and CAMERA.match(cmd):
            to = self.camera
        if to is None:
            self._send(400, b"rejected", "text/plain")
            return
        self.cmd_sock.sendto(cmd.encode(), to)
        self._send(200, b"ok", "text/plain")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--udp-bind", default="172.31.1.1", help="address telemetry is sent to")
    ap.add_argument("--udp-port", type=int, default=5005)
    ap.add_argument("--target", default="172.31.1.246", help="QNX target address")
    ap.add_argument("--cmd-port", type=int, default=5006)
    ap.add_argument("--http", default="127.0.0.1:8080", help="address of the screens")
    ap.add_argument("--phone", default="127.0.0.1:8091", help="address with only the sign-in page")
    ap.add_argument("--camera-port", type=int, default=5007)
    a = ap.parse_args()

    Handler.target = (a.target, a.cmd_port)
    Handler.camera = (a.target, a.camera_port)
    phost, pport = a.phone.rsplit(":", 1)
    Handler.phone_port = int(pport)
    threading.Thread(target=udp_receiver, args=(a.udp_bind, a.udp_port, a.target), daemon=True).start()
    host, port = a.http.rsplit(":", 1)
    srv = ThreadingHTTPServer((host, int(port)), Handler)
    srv.daemon_threads = True
    people = ThreadingHTTPServer((phost, int(pport)), Handler)
    people.daemon_threads = True
    threading.Thread(target=people.serve_forever, daemon=True).start()
    print(f"Cell screen on http://{a.http}  (telemetry {a.udp_bind}:{a.udp_port}, "
          f"commands -> {a.target}:{a.cmd_port})", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
