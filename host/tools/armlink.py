#!/usr/bin/env python3
"""armlink.py - talk to the SurgBot ESP32 arm board from a laptop.

Used to bring up the board before the QNX driver takes over the port.
Protocol: firmware/surgbot_arm/sbproto.h and docs/protocol.md.

    python armlink.py ports                 list serial ports
    python armlink.py monitor COM5          live status (angles, sticks, flags)
    python armlink.py jog COM5              local jog: sticks move the servos,
                                            watch the angles to find the limits
    python armlink.py wave COM5 --servo 2   follow mode: one servo sways
                                            +-10 deg around 90 (needs E-stop closed)
    python armlink.py resume COM5           clear an E-stop latch (switch closed)
    python armlink.py selftest              protocol self-test, no board needed

Needs pyserial (pip install pyserial).
"""
import argparse
import math
import sys
import time
from functools import reduce

BAUD = 921600
NAMES = ["base", "shoulder", "elbow", "gripper"]
FLAGS = [(0x01, "ESTOP"), (0x02, "LATCHED"), (0x04, "LINK-LOST"), (0x08, "LOCAL"),
         (0x10, "CLAMPED"), (0x20, "HOLD"), (0x40, "WAITING")]
S_FIELDS = 14


def checksum(body):
    return reduce(lambda x, c: x ^ c, body.encode("ascii"), 0)


def finish(body):
    return "%s*%02X\n" % (body, checksum(body))


def check(line):
    """Return the body of a line with a valid checksum, else None."""
    line = line.rstrip("\r\n")
    if len(line) < 4 or line[-3] != "*":
        return None
    try:
        want = int(line[-2:], 16)
    except ValueError:
        return None
    body = line[:-3]
    return body if checksum(body) == want else None


def make_j(seq, servo10):
    return finish("J,%d,%s" % (seq & 0xFFFF, ",".join(str(int(v)) for v in servo10)))


def parse_status(body):
    parts = body.split(",")
    if parts[0] != "S" or len(parts) != 1 + S_FIELDS:
        return None
    v = [int(p) for p in parts[1:]]
    return {"seq": v[0], "ms": v[1], "servo": v[2:6], "joy": v[6:10],
            "btn": v[10], "flags": v[11], "jseq": v[12], "bad": v[13]}


def flag_text(f):
    words = [name for bit, name in FLAGS if f & bit]
    return " ".join(words) if words else "FOLLOWING"


def show(st):
    ang = "  ".join("%s %5.1f" % (n[:4], a / 10) for n, a in zip(NAMES, st["servo"]))
    joy = "A(%5d,%5d) B(%5d,%5d)" % tuple(st["joy"])
    btn = ("A" if st["btn"] & 1 else "-") + ("B" if st["btn"] & 2 else "-")
    sys.stdout.write("\r%s | %s %s | %-22s bad %d " % (ang, joy, btn, flag_text(st["flags"]),
                                                       st["bad"]))
    sys.stdout.flush()


class Board:
    def __init__(self, port):
        import serial  # imported here so 'selftest' works without pyserial
        # Opening the port resets most ESP32 boards; give it time to boot.
        self.ser = serial.Serial(port, BAUD, timeout=0.02)
        self.buf = b""
        self.info = None
        self.status = None
        time.sleep(1.5)
        self.ser.reset_input_buffer()
        self.send("?")

    def send(self, text):
        if not text.endswith("\n"):
            text += "\n"
        self.ser.write(text.encode("ascii"))

    def poll(self):
        """Read what has arrived; return the newest status (or None)."""
        self.buf += self.ser.read(4096)
        newest = None
        while b"\n" in self.buf:
            raw, self.buf = self.buf.split(b"\n", 1)
            body = check(raw.decode("ascii", "replace"))
            if body is None:
                continue
            if body.startswith("S,"):
                newest = parse_status(body) or newest
            elif body.startswith("I,"):
                self.info = body
                print("\nboard: " + body)
        if newest:
            self.status = newest
        return newest

    def wait_status(self, secs=2.0):
        end = time.time() + secs
        while time.time() < end:
            if self.poll():
                return self.status
        sys.exit("no status from the board: wrong port, or another program has it open?")


def cmd_ports(_):
    from serial.tools import list_ports
    ports = list(list_ports.comports())
    if not ports:
        print("no serial ports found - is the board plugged in (data cable)?")
    for p in ports:
        print("%-8s %s" % (p.device, p.description))


def cmd_monitor(a):
    b = Board(a.port)
    b.wait_status()
    last = 0
    try:
        while True:
            if b.poll() and time.time() - last > 0.1:
                show(b.status)
                last = time.time()
    except KeyboardInterrupt:
        print()


def cmd_jog(a):
    b = Board(a.port)
    st = b.wait_status()
    if st["flags"] & 0x02:
        sys.exit("E-stop is latched: close the switch, run 'resume', then jog")
    b.send("L")
    print("local jog: A left/right = base, A up/down = shoulder,")
    print("           B up/down = elbow, B left/right = gripper.  Ctrl+C to stop.")
    print("Move each joint slowly to where it is about to touch something and")
    print("note the angle: those are the real limits.")
    last = 0
    try:
        while True:
            if b.poll() and time.time() - last > 0.1:
                show(b.status)
                last = time.time()
    except KeyboardInterrupt:
        b.send("H")
        print("\nheld.")


def cmd_wave(a):
    i = a.servo - 1
    b = Board(a.port)
    st = b.wait_status()
    if st["flags"] & 0x02:
        sys.exit("E-stop is latched: close the switch, run 'resume', then wave")
    start = list(st["servo"])
    print("following: %s sways +-%d deg around 90. Ctrl+C to stop." % (NAMES[i], a.amp))
    seq, t0, last = 1, time.time(), 0
    try:
        while True:
            t = time.time() - t0
            target = list(start)
            # ease in from where the servo is, then a slow sine
            ramp = min(t / 2.0, 1.0)
            centre = start[i] + (900 - start[i]) * ramp
            target[i] = centre + ramp * a.amp * 10 * math.sin(2 * math.pi * 0.25 * t)
            b.ser.write(make_j(seq, target).encode("ascii"))
            seq += 1
            if b.poll() and time.time() - last > 0.1:
                show(b.status)
                last = time.time()
            time.sleep(0.01)
    except KeyboardInterrupt:
        b.send("H")
        print("\nheld.")


def cmd_resume(a):
    b = Board(a.port)
    b.wait_status()
    b.send("R")
    time.sleep(0.2)
    st = b.wait_status()
    if st["flags"] & 0x02:
        print("still latched: the E-stop switch is open (or not wired to GND).")
    else:
        print("latch cleared: " + flag_text(st["flags"]))


def cmd_selftest(_):
    # Same vector as qnx/tests/proto_test.c, so both sides agree byte for byte.
    ok = make_j(1, [900, 900, 900, 900]) == "J,1,900,900,900,900*57\n"
    ok &= check("J,1,900,900,900,900*57") == "J,1,900,900,900,900"
    ok &= check("J,1,800,900,900,900*57") is None
    st = parse_status(check(finish("S,12,3456,900,880,910,1500,-1000,0,25,1000,1,66,11,2")))
    ok &= st is not None and st["servo"][3] == 1500 and st["joy"][0] == -1000
    ok &= flag_text(st["flags"]) == "LATCHED WAITING"
    print("armlink selftest " + ("passed" if ok else "FAILED"))
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("ports")
    sub.add_parser("selftest")
    for name in ("monitor", "jog", "resume"):
        sub.add_parser(name).add_argument("port")
    w = sub.add_parser("wave")
    w.add_argument("port")
    w.add_argument("--servo", type=int, default=1, choices=[1, 2, 3, 4],
                   help="1 base, 2 shoulder, 3 elbow, 4 gripper")
    w.add_argument("--amp", type=int, default=10, help="degrees each way (max 30)")
    a = ap.parse_args()
    if a.cmd == "wave":
        a.amp = max(1, min(a.amp, 30))
    rc = {"ports": cmd_ports, "monitor": cmd_monitor, "jog": cmd_jog, "wave": cmd_wave,
          "resume": cmd_resume, "selftest": cmd_selftest}[a.cmd](a)
    sys.exit(rc or 0)


if __name__ == "__main__":
    main()
