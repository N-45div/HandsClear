#!/usr/bin/env python3
"""com_bridge.py - bridge the SurgBot USB port to QEMU's second UART.

    python host/tools/com_bridge.py COM6 [--tcp 127.0.0.1:7000] [--verbose]

Needs pyserial. Only QNX supplies commands, including watchdog traffic.
"""
import argparse
import select
import socket
import threading
import time
from contextlib import suppress

BAUD = 115200
RETRY = 0.5
IO_TIMEOUT = 0.02
STALL = 0.05          # discard threshold, below the board's watchdog interval
CHUNK = 256


def open_board(ser, port):
    # Keep DTR and RTS low from before open through close, even on retries.
    # Toggling them reboots the ESP32-S3 and snaps the arm to its home pose.
    ser.port = port
    ser.baudrate = BAUD
    ser.timeout = IO_TIMEOUT
    ser.write_timeout = IO_TIMEOUT
    ser.dtr = False
    ser.rts = False
    ser.open()


class Bridge:
    def __init__(self, port, address, serial_factory, verbose=False, log=print):
        self.port = port
        self.address = address
        self.serial_factory = serial_factory
        self.verbose = verbose
        self.log = log
        self.state = None
        self.to_board = self.to_tcp = 0
        self.next_report = time.monotonic() + 5
        self.partial = False

    def status(self, state, error=None):
        if self.state != state:
            self.log(state + (" (%s)" % error if error else ""))
            self.state = state

    def report(self):
        if self.verbose and time.monotonic() >= self.next_report:
            self.log("bytes: TCP -> board %d, board -> TCP %d" %
                     (self.to_board, self.to_tcp))
            self.next_report = time.monotonic() + 5

    def copy(self, ser, sock, stop):
        # A discarded suffix could leave a prefix in the board's parser.
        # Skip THROUGH the next LF in that case. Sending even a bare LF
        # could finish an old command. A fresh full command starts with a
        # letter invalid inside a J's numbers or hex checksum, so the board
        # rejects a joined line. XOR alone cannot rule out a collision.
        resync = self.partial
        drained = time.monotonic()
        pending = None
        while not stop.is_set():
            self.report()
            # Windows select only accepts sockets. Wake on TCP immediately,
            # bounding the wait to check the serial driver even on silence.
            ready, _, _ = select.select([sock], [], [], 0.001)
            polled = time.monotonic()
            n = ser.in_waiting
            if n:
                data = ser.read(min(n, CHUNK))
                sock.sendall(data)
                self.to_tcp += len(data)

            data = sock.recv(CHUNK) if ready else None
            if data == b"":
                raise ConnectionError("TCP closed")
            # Bound both the age and size of outstanding output. A pause
            # in this loop can also leave old input in the TCP receive queue.
            queued = ser.out_waiting
            now = time.monotonic()
            if pending is not None and (now - pending >= STALL or queued > CHUNK):
                raise TimeoutError("serial output stalled")
            if not queued:
                pending = None
            if data and now - drained >= STALL:
                raise TimeoutError("TCP input backlog")
            # Consecutive full reads may be draining an old TCP backlog.
            if not data or len(data) < CHUNK:
                drained = polled
            if not data:
                continue
            if resync:
                _, lf, data = data.partition(b"\n")
                resync = not lf
                if not data:
                    continue

            # Never retry a short or timed-out write. Its prefix may have
            # reached USB even if the driver reports an error.
            self.partial = True
            if pending is None:
                pending = now
            if ser.write(data) != len(data):
                raise OSError("short serial write")
            self.partial = not data.endswith(b"\n")
            self.to_board += len(data)

    def connect(self, ser, stop):
        # Keep the port open while waiting for QEMU. Never connect TCP
        # without a working port or retain a socket across a serial failure.
        while not stop.is_set():
            self.report()
            ser.reset_input_buffer()
            try:
                return socket.create_connection(self.address, timeout=RETRY)
            except OSError as e:
                self.status("waiting for TCP %s:%d" % self.address, e)
                stop.wait(RETRY)

    def purge(self, ser):
        # Purge rather than flush (which would send old bytes). A driver
        # queue that is nonempty or unreadable could mean a split line.
        try:
            if ser.out_waiting:
                self.partial = True
        except OSError:
            self.partial = True
        with suppress(OSError):
            ser.reset_output_buffer()

    def run(self, stop):
        endpoint = "%s:%d" % self.address
        while not stop.is_set():
            self.report()
            ser = self.serial_factory()
            waiting = "waiting for " + self.port
            try:
                open_board(ser, self.port)
                ser.reset_output_buffer()
                sock = self.connect(ser, stop)
                if sock is None:
                    return
                with sock:
                    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                    sock.settimeout(IO_TIMEOUT)
                    self.status("connected %s <-> %s" % (self.port, endpoint))
                    waiting = "disconnected"
                    try:
                        self.copy(ser, sock, stop)
                    finally:
                        self.purge(ser)
            except OSError as e:
                self.status(waiting, e)
            finally:
                with suppress(OSError):
                    ser.close()
            stop.wait(RETRY)


def tcp_address(value):
    host, _, port = value.rpartition(":")
    if not host or not port.isdecimal() or not 1 <= int(port) <= 65535:
        raise argparse.ArgumentTypeError("expected host:port")
    return host, int(port)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("port")
    ap.add_argument("--tcp", type=tcp_address, default="127.0.0.1:7000")
    ap.add_argument("--verbose", action="store_true")
    a = ap.parse_args()
    import serial
    try:
        Bridge(a.port, a.tcp, serial.Serial, a.verbose).run(threading.Event())
    except KeyboardInterrupt:
        print()


if __name__ == "__main__":
    main()
