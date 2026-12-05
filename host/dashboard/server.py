#!/usr/bin/env python3
"""SurgBot dashboard server (Python 3 standard library only).

  QNX telemetry --UDP 5005--> this server --Server-Sent Events--> browser
  browser --POST /cmd--> this server --UDP 5006--> QNX telemetry

Run from WSL/Linux next to the QNX target:
    python3 host/dashboard/server.py
then open http://localhost:8080 in a browser on the same machine.
"""
import argparse
import os
import queue
import re
import socket
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))

# Only these commands are forwarded to the target.
ALLOWED = re.compile(
    r"^(ai [0-8]|unsafe [01]|filter [01]|scale (?:[5-9]|[1-9][0-9]|100)|"
    r"estop|resume|crash|hang (?:[1-9][0-9]{0,3})|reset)$"
)

clients = set()
clients_lock = threading.Lock()


def udp_receiver(bind_ip, port):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind((bind_ip, port))
    while True:
        data, _ = sock.recvfrom(65535)
        with clients_lock:
            targets = list(clients)
        for q in targets:
            try:
                q.put_nowait(data)
            except queue.Full:
                pass  # slow browser: drop this frame, keep the newest ones flowing


class Handler(BaseHTTPRequestHandler):
    server_version = "SurgBotDash/1"
    target = ("172.31.1.246", 5006)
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

    def do_GET(self):
        if self.path in ("/", "/index.html"):
            with open(os.path.join(HERE, "index.html"), "rb") as f:
                self._send(200, f.read(), "text/html; charset=utf-8")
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
        if self.path != "/cmd":
            self._send(404, b"not found", "text/plain")
            return
        n = int(self.headers.get("Content-Length") or 0)
        cmd = self.rfile.read(min(n, 64)).decode("ascii", "replace").strip()
        if not ALLOWED.match(cmd):
            self._send(400, b"rejected", "text/plain")
            return
        self.cmd_sock.sendto(cmd.encode(), self.target)
        self._send(200, b"ok", "text/plain")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--udp-bind", default="172.31.1.1", help="address telemetry is sent to")
    ap.add_argument("--udp-port", type=int, default=5005)
    ap.add_argument("--target", default="172.31.1.246", help="QNX target address")
    ap.add_argument("--cmd-port", type=int, default=5006)
    ap.add_argument("--http", default="127.0.0.1:8080", help="dashboard address")
    a = ap.parse_args()

    Handler.target = (a.target, a.cmd_port)
    threading.Thread(target=udp_receiver, args=(a.udp_bind, a.udp_port), daemon=True).start()
    host, port = a.http.rsplit(":", 1)
    srv = ThreadingHTTPServer((host, int(port)), Handler)
    srv.daemon_threads = True
    print(f"SurgBot dashboard on http://{a.http}  (telemetry {a.udp_bind}:{a.udp_port}, "
          f"commands -> {a.target}:{a.cmd_port})", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
