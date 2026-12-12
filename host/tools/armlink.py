#!/usr/bin/env python3
"""armlink.py - talk to the SurgBot ESP32 arm board from a laptop.

Used to bring up the board before the QNX driver takes over the port.
Protocol: firmware/surgbot_arm/sbproto.h and docs/protocol.md.

    python armlink.py ports                 list serial ports
    python armlink.py park COM5             confirm empty arm aligned at rest, enable PWM
    python armlink.py monitor COM5          live status (angles, sticks, flags)
    python armlink.py jog COM5              local jog: sticks move the servos,
                                            watch the angles to find the limits
    python armlink.py wave COM5 --servo 2   follow mode: one servo sways
                                            +-10 deg around 90 (needs E-stop closed)
    python armlink.py resume COM5           clear an E-stop latch (switch closed)
    python armlink.py calib COM5            guided calibration: which servo is
                                            which, straight/level poses, safe
                                            limits, link lengths -> arm_calib.json
    python armlink.py selftest              protocol self-test, no board needed

Needs pyserial (pip install pyserial).
"""
import argparse
import math
import sys
import time
from functools import reduce

BAUD = 115200
NAMES = ["base", "shoulder", "elbow", "gripper"]
FLAGS = [(0x01, "ESTOP"), (0x02, "LATCHED"), (0x04, "LINK-LOST"), (0x08, "LOCAL"),
         (0x10, "CLAMPED"), (0x20, "HOLD"), (0x40, "WAITING"), (0x80, "NO-POSE")]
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
        # Keep DTR and RTS low from before the port opens until after it
        # closes: on the ESP32-S3 native USB port (and boards with an
        # auto-reset circuit) toggling them reboots the board, and a reboot
        # interrupts PWM.
        self.ser = serial.Serial()
        self.ser.port = port
        self.ser.baudrate = BAUD
        self.ser.timeout = 0.02
        self.ser.dtr = False
        self.ser.rts = False
        self.ser.open()
        self.buf = b""
        self.info = None
        self.status = None
        time.sleep(0.2)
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


def cmd_park(a):
    b = Board(a.port)
    st = b.wait_status()
    if not st["flags"] & 0x80:
        sys.exit("Board already has a pose. Leave it held.")
    if st["flags"] & 3:
        sys.exit("Close the stop switch and run resume first.")
    show(st)
    if input("\nServo power off, arm empty and aligned at these angles? Type PARK: ") != "PARK":
        sys.exit("PWM still off.")
    b.send(finish("P"))
    time.sleep(0.2)
    if b.wait_status()["flags"] & 0x80:
        sys.exit("Pose still unknown. Leave servo power off.")
    print("Park confirmed. PWM on.")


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
    if st["flags"] & 0x80:
        sys.exit("No saved pose: run park first (docs/first-run.md)")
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
    if st["flags"] & 0x80:
        sys.exit("No saved pose: run park first (docs/first-run.md)")
    if st["flags"] & 0x02:
        sys.exit("E-stop is latched: close the switch, run 'resume', then wave")
    start = list(st["servo"])
    b.send("H")          # the board ignores J until it has seen an H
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


def getkey(timeout):
    """One keypress within timeout seconds, or None. Arrows -> 'LEFT'/'RIGHT'."""
    end = time.time() + timeout
    if sys.platform == "win32":
        import msvcrt
        while time.time() < end:
            if msvcrt.kbhit():
                k = msvcrt.getwch()
                if k in ("\x00", "\xe0"):
                    k2 = msvcrt.getwch()
                    return {"K": "LEFT", "M": "RIGHT", "H": "UP", "P": "DOWN"}.get(k2)
                return k
            time.sleep(0.005)
        return None
    import select
    import termios
    import tty
    fd = sys.stdin.fileno()
    old = termios.tcgetattr(fd)
    try:
        tty.setcbreak(fd)
        r, _, _ = select.select([sys.stdin], [], [], max(timeout, 0))
        if not r:
            return None
        k = sys.stdin.read(1)
        if k == "\x1b":
            seq = sys.stdin.read(2)
            return {"[D": "LEFT", "[C": "RIGHT", "[A": "UP", "[B": "DOWN"}.get(seq)
        return k
    finally:
        termios.tcsetattr(fd, termios.TCSADRAIN, old)


class Driver:
    """Streams J lines so the board follows self.t (tenths of a degree)."""

    def __init__(self, board):
        self.b = board
        self.seq = 1
        self.t = list(board.status["servo"])
        board.send("H")      # the board ignores J until it has seen an H

    def tick(self):
        self.b.ser.write(make_j(self.seq, self.t).encode("ascii"))
        self.seq += 1
        self.b.poll()

    def settle(self, secs):
        end = time.time() + secs
        while time.time() < end:
            self.tick()
            time.sleep(0.02)

    def goto(self, i, v10):
        self.t[i] = int(v10)
        # wait until the slew-limited servo is there (or close enough)
        end = time.time() + 3
        while time.time() < end:
            self.tick()
            if abs(self.b.status["servo"][i] - self.t[i]) <= 5:
                break
            time.sleep(0.02)

    def wiggle(self, i, amp10=60):
        c = self.t[i]
        t0 = time.time()
        while time.time() - t0 < 3.0:
            self.t[i] = int(c + amp10 * math.sin(2 * math.pi * (time.time() - t0) / 1.5))
            self.tick()
            time.sleep(0.02)
        self.t[i] = c
        self.settle(0.5)

    def jog(self, i, marks, help_text):
        """Keyboard jog of slot i. marks: {key: description}. Returns {key: angle10}."""
        print(help_text)
        print("  keys: a/d or <-/-> = 1 deg,  A/D = 5 deg,  " +
              ",  ".join("%s = %s" % (k, d) for k, d in marks.items()) + ",  q = abort")
        got = {}
        last = 0
        while len(got) < len(marks):
            k = getkey(0.02)
            step = {"a": -10, "LEFT": -10, "d": 10, "RIGHT": 10, "A": -50, "D": 50}.get(k)
            if step:
                self.t[i] = max(0, min(1800, self.t[i] + step))
            elif k in marks:
                got[k] = self.t[i]
                sys.stdout.write("\n  %s at %.1f deg\n" % (marks[k], self.t[i] / 10))
            elif k in ("q", "\x03"):
                raise KeyboardInterrupt
            self.tick()
            st = self.b.status
            if time.time() - last > 0.1:
                f = st["flags"]
                warn = ""
                if f & 0x10:
                    warn = "  << firmware limit"
                if f & 0x03:
                    warn = "  << E-STOP: servos frozen"
                sys.stdout.write("\r  target %5.1f  servo %5.1f%-30s" %
                                 (self.t[i] / 10, st["servo"][i] / 10, warn))
                sys.stdout.flush()
                last = time.time()
        print()
        return got


def ask(prompt, options):
    while True:
        a = input(prompt).strip().lower()
        if a in options:
            return a


def cmd_calib(a):
    b = Board(a.port)
    try:
        calibrate(a, b)
    except KeyboardInterrupt:
        b.send("H")
        print("\naborted - arm held where it is.")
        return 1


def calibrate(a, b):
    import json
    st = b.wait_status()
    if st["flags"] & 0x80:
        sys.exit("No saved pose. See docs/first-run.md before park.")
    if st["flags"] & 0x03:
        b.send("R")
        time.sleep(0.3)
        st = b.wait_status()
        if st["flags"] & 0x03:
            sys.exit("E-stop is open: check the switch and retry")
    pins = [42, 41, 47, 21]
    d = Driver(b)
    d.settle(0.3)
    print("\nSurgBot arm calibration.  Keep a hand near the adapter plug:")
    print("if anything hums loudly or pushes into the frame, pull it out.\n")

    # 1. which servo is which
    role = {}
    for i in range(4):
        while True:
            input("Press Enter, then watch the arm: slot %d (GPIO%d) wiggles +-6 deg..." %
                  (i + 1, pins[i]))
            d.wiggle(i)
            r = ask("Which joint moved?  b base / s shoulder / e elbow / g gripper / "
                    "r repeat: ", "bsegr")
            if r != "r":
                break
        role[r] = i
    if sorted(role) != ["b", "e", "g", "s"]:
        sys.exit("each joint must move exactly once - got %s; check the wiring" % role)
    slot = {"base": role["b"], "shoulder": role["s"], "elbow": role["e"],
            "gripper": role["g"]}

    cal = {"port": a.port, "pins_by_joint": {k: pins[v] for k, v in slot.items()}}
    LH = {"[": "lowest safe angle", "]": "highest safe angle"}

    # 2. base
    i = slot["base"]
    m = d.jog(i, {"f": "straight ahead"},
              "\nBASE: turn until the arm points straight ahead (where the gripper "
              "should face at rest), press f.")
    d.goto(i, m["f"] + 100)
    s = ask("Base moved +10 deg. Standing behind the arm, did it turn to its LEFT or "
            "RIGHT?  l/r: ", "lr")
    d.goto(i, m["f"])
    lim = d.jog(i, LH, "Now turn slowly each way to just before a cable pulls or a part "
                "touches (or ~70 deg), mark [ and ].  Then it returns to straight ahead.")
    d.goto(i, m["f"])
    cal["base"] = {"fwd": m["f"], "left_is_plus": s == "l",
                   "lo": min(lim.values()), "hi": max(lim.values())}

    # 3. shoulder
    i = slot["shoulder"]
    m = d.jog(i, {"v": "upper arm vertical"},
              "\nSHOULDER: move until the orange upper arm stands straight up, press v.")
    d.goto(i, m["v"] + 100)
    s = ask("Shoulder moved +10 deg. Did the upper arm lean BACK (away from the gripper) "
            "or FORWARD?  b/f: ", "bf")
    d.goto(i, m["v"])
    lim = d.jog(i, LH, "Lean it slowly each way to just before the arm or gripper would "
                "touch the base or table, mark [ and ].")
    d.goto(i, m["v"])
    cal["shoulder"] = {"vert": m["v"], "back_is_plus": s == "b",
                       "lo": min(lim.values()), "hi": max(lim.values())}

    # 4. elbow (upper arm held vertical)
    i = slot["elbow"]
    m = d.jog(i, {"v": "forearm level"},
              "\nELBOW (upper arm is vertical): move until the forearm is level "
              "(horizontal, pointing forward), press v.")
    d.goto(i, m["v"] + 100)
    s = ask("Elbow moved +10 deg. Did the gripper end go UP or DOWN?  u/d: ", "ud")
    d.goto(i, m["v"])
    lim = d.jog(i, LH, "Move it slowly each way to just before it touches the upper arm, "
                "base or table, mark [ and ].")
    d.goto(i, m["v"])
    cal["elbow"] = {"level": m["v"], "up_is_plus": s == "u",
                    "lo": min(lim.values()), "hi": max(lim.values())}

    # 5. gripper
    i = slot["gripper"]
    m = d.jog(i, {"o": "open (wide, not straining)", "c": "closed (jaws just touch)"},
              "\nGRIPPER: set it open, press o; then closed so the jaws just touch "
              "without squeezing, press c.")
    d.goto(i, (m["o"] + m["c"]) // 2)
    cal["gripper"] = {"open": m["o"], "closed": m["c"]}

    b.send("H")
    print("\nheld. Now measure with a ruler (mm, centre of each servo shaft):")
    for key, what in (("base_h", "table to shoulder shaft"),
                      ("l1", "shoulder shaft to elbow shaft"),
                      ("l2", "elbow shaft to the point between the gripper jaws")):
        while True:
            try:
                cal[key] = float(input("  %s: " % what))
                break
            except ValueError:
                pass
    out = a.out
    with open(out, "w") as f:
        json.dump(cal, f, indent=2)
    print("\nsaved %s:\n%s" % (out, json.dumps(cal, indent=2)))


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
    for name in ("monitor", "jog", "resume", "park"):
        sub.add_parser(name).add_argument("port")
    w = sub.add_parser("wave")
    w.add_argument("port")
    w.add_argument("--servo", type=int, default=1, choices=[1, 2, 3, 4],
                   help="1 base, 2 shoulder, 3 elbow, 4 gripper")
    w.add_argument("--amp", type=int, default=10, help="degrees each way (max 30)")
    c = sub.add_parser("calib")
    c.add_argument("port")
    c.add_argument("--out", default="arm_calib.json")
    a = ap.parse_args()
    if a.cmd == "wave":
        a.amp = max(1, min(a.amp, 30))
    rc = {"ports": cmd_ports, "park": cmd_park, "monitor": cmd_monitor, "jog": cmd_jog, "wave": cmd_wave,
          "resume": cmd_resume, "calib": cmd_calib, "selftest": cmd_selftest}[a.cmd](a)
    sys.exit(rc or 0)


if __name__ == "__main__":
    main()
