#!/usr/bin/env python3
"""Hardware-free Windows test: python host/tests/bridge_test.py"""
import socket
import sys
import threading
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from unittest.mock import patch

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import com_bridge

TIMEOUT = 5


def check(ok, message):
    if not ok:
        raise AssertionError(message)


class Board:
    """One physical board, with a new fake port handle on each retry."""
    def __init__(self):
        self.changed = threading.Condition()
        self.online = True
        self.opens = self.closes = 0
        self.rx = bytearray()
        self.tx = bytearray()
        self.queued = bytearray()
        self.discarded = bytearray()
        self.hold = False
        self.short = False
        self.messages = []

    def log(self, message):
        with self.changed:
            self.messages.append(message)
            self.changed.notify_all()

    def wait(self, predicate, message):
        with self.changed:
            check(self.changed.wait_for(predicate, TIMEOUT),
                  "%s, log %r" % (message, self.messages))

    def expect(self, data):
        self.wait(lambda: len(self.tx) >= len(data), "missing serial data")
        with self.changed:
            check(self.tx == data, "unexpected serial data %r" % self.tx)
            self.tx.clear()


class FakeSerial:
    def __init__(self, board):
        self.board = board
        self.dtr = self.rts = True
        self.opened = False

    def open(self):
        check(self.dtr is False and self.rts is False, "reset lines high at open")
        check(self.port == "FAKE" and self.baudrate == 115200, "serial settings")
        check(0 < self.write_timeout < 0.1, "unbounded serial write")
        with self.board.changed:
            if not self.board.online:
                raise OSError("unplugged")
            self.opened = True
            self.board.opens += 1

    def close(self):
        check(not self.dtr and not self.rts, "reset lines high at close")
        if self.opened:
            self.opened = False
            self.board.closes += 1

    def reset_input_buffer(self):
        with self.board.changed:
            self.board.rx.clear()

    def reset_output_buffer(self):
        with self.board.changed:
            self.board.discarded.extend(self.board.queued)
            self.board.queued.clear()

    @property
    def in_waiting(self):
        with self.board.changed:
            if not self.board.online:
                raise OSError("unplugged")
            return len(self.board.rx)

    @property
    def out_waiting(self):
        with self.board.changed:
            return len(self.board.queued)

    def read(self, n):
        with self.board.changed:
            data = bytes(self.board.rx[:n])
            del self.board.rx[:n]
            return data

    def write(self, data):
        b = self.board
        with b.changed:
            if not b.online:
                raise OSError("unplugged")
            if b.short:
                b.short = False
                data = data[:1] if len(data) > 1 else b""
            (b.queued if b.hold else b.tx).extend(data)
            b.changed.notify_all()
            return len(data)


def accept(server, board):
    peer, _ = server.accept()
    peer.settimeout(TIMEOUT)
    board.wait(lambda: board.messages[-1].startswith("connected "), "no connection")
    return peer


def send_status(board, peer, data):
    with board.changed:
        board.rx.extend(data)
    received = bytearray()
    while len(received) < len(data):
        block = peer.recv(len(data) - len(received))
        check(block, "unexpected TCP EOF")
        received.extend(block)
    check(received == data, "wrong TCP data")


def exercise(server, board):
    # Reserve a unique loopback port, but don't listen until a retry is due.
    board.wait(lambda: any(m.startswith("waiting for TCP") for m in board.messages),
               "did not notice missing server")
    server.listen()
    with accept(server, board) as peer:
        print("ok  missing TCP server then startup, DTR/RTS low before open")
        data = bytes(range(256))
        send_status(board, peer, data)
        with board.changed:
            check(not board.changed.wait_for(lambda: board.tx, 0.2),
                  "sent bytes during TCP silence")
        print("ok  silent TCP sends nothing to board")
        peer.sendall(data)
        board.expect(data)
        peer.sendall(b"\n")
        board.expect(b"\n")
        print("ok  all 256 byte values both ways")

    with accept(server, board) as peer:
        peer.sendall(b"after TCP drop\n")
        board.expect(b"after TCP drop\n")
        print("ok  TCP drop and reconnect")

        # Queue TCP input while the fake driver is inaccessible. The old
        # socket must be gone before any replacement port can receive it.
        with board.changed:
            board.online = False
            peer.sendall(b"stale on old socket\n")
        board.wait(lambda: board.messages[-1].startswith("waiting for FAKE"),
                   "did not retry serial open")
        with board.changed:
            board.online = True

    with accept(server, board) as peer:
        peer.sendall(b"after replug\n")
        board.expect(b"after replug\n")
        send_status(board, peer, b"status after replug\n")
        print("ok  serial loss and return, old TCP input discarded")

        with board.changed:
            board.hold = True
        peer.sendall(b"stuck in driver\n")
        board.wait(lambda: any("serial output stalled" in m for m in board.messages),
                   "serial output stall ignored")
        with board.changed:
            check(board.discarded and not board.queued, "driver queue not purged")
            board.hold = False

    with accept(server, board) as peer:
        peer.sendall(b"possible tail\nfresh\n")
        board.expect(b"fresh\n")
        print("ok  stalled serial output purged, split line discarded")
        with board.changed:
            board.short = True
        peer.sendall(b"broken write\n")
        board.wait(lambda: any("short serial write" in m for m in board.messages),
                   "short write ignored")

    with accept(server, board) as peer:
        peer.sendall(b"tail\nnext\n")
        board.wait(lambda: board.tx.endswith(b"next\n"), "no recovery from short write")
        check(board.tx in (b"bnext\n", b"next\n"), "retried a partial write")
        print("ok  short write abandoned, no replay or synthetic delimiter")


def main():
    stop = threading.Event()
    board = Board()
    with socket.socket() as server, patch.object(com_bridge, "RETRY", 0.05):
        server.bind(("127.0.0.1", 0))
        server.settimeout(TIMEOUT)
        bridge = com_bridge.Bridge("FAKE", server.getsockname(), lambda: FakeSerial(board),
                                   log=board.log)
        with ThreadPoolExecutor(max_workers=1) as pool:
            worker = pool.submit(bridge.run, stop)
            try:
                exercise(server, board)
            finally:
                stop.set()
                worker.result(timeout=TIMEOUT)
    check(board.opens == board.closes, "serial port left open")
    bridge.next_report = 0
    bridge.report()
    check(not any(m.startswith("bytes:") for m in board.messages), "unsolicited counts")
    bridge.verbose = True
    bridge.report()
    bridge.report()
    reports = [m for m in board.messages if m.startswith("bytes:")]
    check(reports == ["bytes: TCP -> board %d, board -> TCP %d" %
                      (bridge.to_board, bridge.to_tcp)], "verbose reporting")
    print("ok  clean shutdown and verbose-only byte counts")
    print("bridge_test passed")


if __name__ == "__main__":
    main()
