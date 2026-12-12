#!/usr/bin/env python3
"""Let phones on the local network open the sign-in page of the robot cell.

    python host/tools/phone_relay.py            on Windows, next to the server
    python host/tools/phone_relay.py --qr q.png also write a QR code of the address
                                                (needs opencv-python)

The server runs inside WSL, which phones cannot reach. This passes connections
from this machine's network address to port 8091 and to no other port. That port
has the sign-in page and nothing that stops or starts the arm.

The page is plain HTTP: anybody on the same network can read the codes. Use your
own hotspot, not a public one. Stop it with Ctrl-C when you are done. The first
time, Windows asks whether Python may accept connections.
"""
import argparse
import socket
import threading

PORT = 8091
MOST = 24                       # connections at a time


def my_address():
    """The address this machine uses on the network. Sends nothing."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect(("192.0.2.1", 9))
        return s.getsockname()[0]


def copy(a, b):
    try:
        while data := a.recv(65536):
            b.sendall(data)
    except OSError:
        pass
    for s in (a, b):            # one side gone: end both
        try:
            s.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass


def serve(phone, target, free):
    try:
        with phone, socket.create_connection(target, timeout=5) as cell:
            cell.settimeout(None)
            back = threading.Thread(target=copy, args=(cell, phone), daemon=True)
            back.start()
            copy(phone, cell)
            back.join()
    except OSError as e:
        print("the cell screen's server does not answer:", e, flush=True)
    finally:
        free.release()


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--listen", help="address to listen on (default: this machine's network address)")
    ap.add_argument("--qr", metavar="FILE", help="write a QR code of the page's address")
    a = ap.parse_args()
    host = a.listen or my_address()
    url = f"http://{host}:{PORT}/"
    if a.qr:
        import cv2
        code = cv2.QRCodeEncoder.create().encode(url)
        code = cv2.copyMakeBorder(code, 2, 2, 2, 2, cv2.BORDER_CONSTANT, value=255)
        cv2.imwrite(a.qr, cv2.resize(code, None, fx=16, fy=16, interpolation=cv2.INTER_NEAREST))
    free = threading.BoundedSemaphore(MOST)
    with socket.create_server((host, PORT)) as door:
        print(f"Phones on this network: {url}", flush=True)
        door.settimeout(0.5)    # so that Ctrl-C works on Windows
        while True:
            try:
                phone, _ = door.accept()
            except TimeoutError:
                continue
            phone.settimeout(None)
            if not free.acquire(blocking=False):
                phone.close()
                continue
            threading.Thread(target=serve, args=(phone, ("127.0.0.1", PORT), free), daemon=True).start()


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
