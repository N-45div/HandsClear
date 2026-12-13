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
        self.status_at = 0.0
        time.sleep(0.2)
        self.ser.reset_input_buffer()
        self.send("?")

    def fresh(self):
        """Forget everything received so far: only what the board says from now on counts."""
        self.ser.reset_input_buffer()
        self.buf = b""
        self.status = None
        self.status_at = 0.0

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
            self.status_at = time.time()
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
        sys.exit("The board already has a pose. Leave it held.")
    if st["flags"] & 3:
        sys.exit("Close the stop switch and run resume first.")
    show(st)
    print("\n\nBefore you go on:")
    print("  - the 5 V servo adapter is NOT plugged in")
    print("  - the arm is empty and stands in the rest pose on its support")
    print("  - your hands are away from the arm")
    if input("Type PARK to start the signal to the servos: ") != "PARK":
        sys.exit("The servos stay off.")
    b.fresh()
    b.send(finish("P"))
    end = time.time() + 10
    st = None
    while time.time() < end:
        if b.poll():
            st = b.status
            if not st["flags"] & 0x80:
                break
    if st is None or st["flags"] & 0x80:
        sys.exit("The board did not bring the servos up. Leave the adapter out and read docs/first-run.md.")
    if st["flags"] & 3:
        sys.exit("The stop switch opened. Leave the adapter out.")
    print("Parked. The signal is on at the rest pose.")
    print("Keep your hands away. Now plug in the servo adapter.")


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
        sys.exit("No pose: run park first (docs/first-run.md)")
    if st["flags"] & 0x02:
        sys.exit("E-stop is latched: close the switch, run 'resume', then jog")
    print("Local jog. The arm moves only while you hold a stick button down, slowly,")
    print("and only 50/30/40/40 degrees (base, shoulder, elbow, gripper) from the rest pose (an arm outside that may only move back).")
    print("A left/right = base, A up/down = shoulder, B up/down = elbow, B left/right = gripper.")
    print("Never jog with a block in the jaws. Hands clear, adapter plug in reach. Ctrl+C to stop.")
    print("Keep every stick button up when it starts: the sticks move nothing until all were seen up.")
    # One H, now. The board starts a jog only just after an H, and never again by itself.
    b.fresh()
    end = time.time() + 2
    while not (b.status and b.status["flags"] & 0x20):
        if time.time() > end:
            sys.exit("The board did not accept the hold. Nothing moved.")
        b.send("H")
        b.poll()
        time.sleep(0.04)
    last = 0
    try:
        while True:
            b.send("L")             # the board stops by itself when these stop
            b.poll()
            if b.status and time.time() - last > 0.1:
                show(b.status)
                last = time.time()
            if b.status and b.status["flags"] & 0x87:
                print("\nThe board stopped (%s)." % flag_text(b.status["flags"]))
                if b.status["flags"] & 0x04:
                    print("The link was lost for a moment, so the jog is over and the arm is held.")
                print("It does not start again by itself. Run the jog command again if you want to go on.")
                return 1
            time.sleep(0.04)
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
        while True:               # look at the keyboard at least once, also with timeout 0
            if msvcrt.kbhit():
                k = msvcrt.getwch()
                if k in ("\x00", "\xe0"):
                    k2 = msvcrt.getwch()
                    return {"K": "LEFT", "M": "RIGHT", "H": "UP", "P": "DOWN"}.get(k2)
                return k
            if time.time() >= end:
                return None
            time.sleep(0.005)
    import atexit
    import os
    import select
    import termios
    import tty
    fd = sys.stdin.fileno()
    if not getattr(getkey, "old", None):
        # Once for the whole run: switching back and forth would drop typed keys.
        getkey.old = termios.tcgetattr(fd)
        atexit.register(termios.tcsetattr, fd, termios.TCSADRAIN, getkey.old)
        tty.setcbreak(fd)
    r, _, _ = select.select([fd], [], [], max(timeout, 0))
    if not r:
        return None
    k = os.read(fd, 1).decode("ascii", "replace")
    if k == "\x1b":
        seq = ""
        while select.select([fd], [], [], 0.02)[0] and len(seq) < 2:
            seq += os.read(fd, 1).decode("ascii", "replace")
        return {"[D": "LEFT", "[C": "RIGHT", "[A": "UP", "[B": "DOWN"}.get(seq)
    return k


class Fault(Exception):
    pass


# How far calibration may move each joint from the REST POSE (HOME, the pose of the board after
# park), in tenths of a degree, down and up in servo angle. It is a window around HOME, not around
# the pose the arm happens to have, so that several runs cannot add up. An arm outside the window
# may only move back towards it. The lowest the jaws can be, with the sample lengths 55, 110, 120,
# is at the corner shoulder 50 degrees forward and the elbow at its low end (servo 119 degrees,
# the forearm 73 degrees below level): z = 55 + 110 sin 40 + 120 sin(40 - 113) = 11 mm. The jog of the
# board has a smaller window (37 mm at its worst corner). A longer forearm sinks lower: the tool
# says so when it asks.
HOME = [900, 450, 1420, 900]
CAL_LO = [500, 500, 230, 400]
CAL_HI = [500, 500, 400, 400]
CAL_SPAN = [max(a, b) for a, b in zip(CAL_LO, CAL_HI)]
RAMP = 3                      # tenths of a degree per 20 ms tick: 15 degrees a second
SLOTS = {"base": 42, "shoulder": 41, "elbow": 47, "gripper": 21}   # GPIO of servo slot 1..4


class Driver:
    """Streams J lines so the board follows self.goal (tenths of a degree), slowly.
    It stops with Fault if the board stops, and keeps the link alive during questions."""

    def __init__(self, board):
        self.b = board
        self.seq = 1
        self.t = list(board.status["servo"])
        self.goal = list(self.t)
        # The window is around HOME. Where the arm stands outside it, it may only go back.
        self.lo = [max(0, min(h - w, v)) for h, w, v in zip(HOME, CAL_LO, self.t)]
        self.hi = [min(1800, max(h + w, v)) for h, w, v in zip(HOME, CAL_HI, self.t)]
        getkey(0)            # keys are read one by one from here on
        board.fresh()
        board.send("H")      # the board ignores J until it has seen an H
        end = time.time() + 2
        while time.time() < end and not (board.poll() and board.status["flags"] & 0x20):
            pass
        if not board.status or board.status["flags"] & 0x20 == 0:
            raise Fault("the board did not accept the hold")

    def tick(self):
        st = self.b.status
        if st["flags"] & 0x87:
            raise Fault("the board stopped: " + flag_text(st["flags"]))
        for i in range(4):
            d = max(-RAMP, min(RAMP, self.goal[i] - self.t[i]))
            self.t[i] += d
        self.b.ser.write(make_j(self.seq, self.t).encode("ascii"))
        self.seq += 1
        before = time.time()
        self.b.poll()
        if time.time() - self.b.status_at > 0.5:
            raise Fault("no status from the board")
        time.sleep(max(0, 0.02 - (time.time() - before)))

    def settle(self, secs):
        end = time.time() + secs
        while time.time() < end:
            self.tick()

    def goto(self, i, v10):
        self.goal[i] = max(self.lo[i], min(self.hi[i], int(v10)))
        end = time.time() + 20
        while time.time() < end:
            self.tick()
            if self.t[i] == self.goal[i] and abs(self.b.status["servo"][i] - self.goal[i]) <= 5:
                return
        raise Fault("a servo did not arrive")

    def wiggle(self, i, amp10=40):
        c = self.goal[i]
        t0 = time.time()
        while time.time() - t0 < 3.0:
            self.goal[i] = int(c + amp10 * math.sin(2 * math.pi * (time.time() - t0) / 3.0))
            self.t[i] = self.goal[i]
            self.tick()
        self.goto(i, c)

    def ask(self, prompt, options=None):
        """A line typed by the user, with the link kept alive while waiting."""
        sys.stdout.write(prompt)
        sys.stdout.flush()
        word = ""
        while True:
            self.tick()
            k = getkey(0)
            if k in ("\r", "\n"):
                print()
                if options is None or word.strip().lower() in options:
                    return word.strip().lower()
                sys.stdout.write(prompt)
                sys.stdout.flush()
                word = ""
            elif k in ("\x03",):
                raise KeyboardInterrupt
            elif k in ("\x08", "\x7f"):
                word = word[:-1]
            elif k and len(k) == 1 and k.isprintable():
                word += k
                sys.stdout.write(k)
                sys.stdout.flush()

    def jog(self, i, marks, help_text):
        """Keyboard jog of slot i. marks: {key: description}. Returns {key: angle10},
        the angles the board reported back, once the servo had arrived."""
        print(help_text)
        print("  keys: a/d or <-/-> = 1 deg,  A/D = 3 deg,  " +
              ",  ".join("%s = %s" % (k, d) for k, d in marks.items()) + ",  q = abort")
        print("  (the joint stays within %d degrees down and %d up of the rest pose)" %
              (CAL_LO[i] // 10, CAL_HI[i] // 10))
        got = {}
        last = 0
        while len(got) < len(marks):
            k = getkey(0)
            step = {"a": -10, "LEFT": -10, "d": 10, "RIGHT": 10, "A": -30, "D": 30}.get(k)
            if step:
                self.goal[i] = max(self.lo[i], min(self.hi[i], self.goal[i] + step))
            elif k in marks:
                st = self.b.status
                if abs(st["servo"][i] - self.goal[i]) > 5 or self.t[i] != self.goal[i]:
                    sys.stdout.write("\n  not there yet, wait a moment and press again\n")
                else:
                    got[k] = st["servo"][i]
                    sys.stdout.write("\n  %s at %.1f deg\n" % (marks[k], got[k] / 10))
            elif k in ("q", "\x03"):
                raise KeyboardInterrupt
            self.tick()
            st = self.b.status
            if time.time() - last > 0.1:
                warn = "  << end of range" if self.goal[i] in (self.lo[i], self.hi[i]) else ""
                if st["flags"] & 0x10:
                    warn = "  << firmware limit"
                sys.stdout.write("\r  target %5.1f  servo %5.1f%-30s" %
                                 (self.goal[i] / 10, st["servo"][i] / 10, warn))
                sys.stdout.flush()
                last = time.time()
        print()
        return got


def cmd_calib(a):
    b = Board(a.port)
    try:
        calibrate(a, b)
    except KeyboardInterrupt:
        b.send("H")
        print("\naborted - arm held where it is.")
        return 1
    except Fault as f:
        b.send("H")
        print("\nStopped: %s. Nothing was saved. Unplug the servo adapter, find the cause," % f)
        print("then resume, park and start again (docs/first-run.md).")
        return 1


def calibrate(a, b):
    import json
    st = b.wait_status()
    if st["flags"] & 0x80:
        sys.exit("No pose. See docs/first-run.md before park.")
    if st["flags"] & 0x03:
        b.send("R")
        time.sleep(0.3)
        st = b.wait_status()
        if st["flags"] & 0x03:
            sys.exit("E-stop is open: check the switch and retry")
    d = Driver(b)
    print("\nSurgBot arm calibration. It moves one servo at a time, slowly, and only a")
    print("little way from the rest pose. Before you go on:")
    print("  - no block in the jaws, nothing under or beside the arm, hands out of the way")
    print("  - the plug of the 5 V servo adapter is in reach: pull it if anything is wrong")
    print("  - the stop switch is close. It stops this program and the board.")
    d.ask("Type GO when that is true: ", ("go",))

    # 1. which servo is which. The software needs: base GPIO42, shoulder GPIO41,
    #    elbow GPIO47, gripper GPIO21, in slots 1 to 4.
    names = ["base", "shoulder", "elbow", "gripper"]
    pins = [SLOTS[n] for n in names]
    role = {}
    for i in range(4):
        while True:
            d.ask("Press Enter, then watch the arm: slot %d (GPIO%d) wiggles +-4 deg..." %
                  (i + 1, pins[i]))
            d.wiggle(i)
            r = d.ask("Which joint moved?  b base / s shoulder / e elbow / g gripper / "
                      "r repeat: ", tuple("bsegr"))
            if r != "r":
                break
        role[r] = i
    if sorted(role) != ["b", "e", "g", "s"]:
        sys.exit("each joint must move exactly once - got %s; check the wiring" % role)
    for r, i in role.items():
        want = "bseg".index(r)
        if i != want:
            sys.exit("The %s is plugged into slot %d (GPIO%d). The software needs it in slot %d "
                     "(GPIO%d). Swap the plugs, then run park and calib again." %
                     (names[want], i + 1, pins[i], want + 1, pins[want]))
    slot = {n: i for i, n in enumerate(names)}

    cal = {"port": a.port, "pins_by_joint": dict(SLOTS)}
    LH = {"[": "lowest safe angle", "]": "highest safe angle"}

    # 2. base
    i = slot["base"]
    m = d.jog(i, {"f": "straight ahead"},
              "\nBASE: turn until the arm points straight ahead (where the gripper "
              "should face at rest), press f.")
    d.goto(i, m["f"] + 50)
    s = d.ask("Base moved +5 deg. Standing behind the arm, did it turn to its LEFT or "
              "RIGHT?  l/r: ", ("l", "r"))
    d.goto(i, m["f"])
    lim = d.jog(i, LH, "Now turn slowly each way to just before a cable pulls or a part "
                "touches, mark [ and ].  Then it returns to straight ahead.")
    d.goto(i, m["f"])
    cal["base"] = {"fwd": m["f"], "left_is_plus": s == "l",
                   "lo": min(lim.values()), "hi": max(lim.values())}

    # 3. shoulder
    i = slot["shoulder"]
    m = d.jog(i, {"v": "upper arm vertical"},
              "\nSHOULDER: move until the upper arm stands straight up, press v.")
    d.goto(i, m["v"] + 50)
    s = d.ask("Shoulder moved +5 deg. Did the upper arm lean BACK (away from the gripper) "
              "or FORWARD?  b/f: ", ("b", "f"))
    d.goto(i, m["v"])
    lim = d.jog(i, LH, "Lean it slowly each way, only to just before the arm or gripper would "
                "come near the base or table, mark [ and ].\nWatch the jaws: leaning forward lowers "
                "them. The sample arm (55, 110, 120 mm) is still 3 cm over the table after 50 degrees;\n"
                "a longer forearm or a shorter upper arm is not. Mark the limit while the jaws "
                "are at least 3 cm over the table.")
    d.goto(i, m["v"])
    cal["shoulder"] = {"vert": m["v"], "back_is_plus": s == "b",
                       "lo": min(lim.values()), "hi": max(lim.values())}

    # 4. elbow (upper arm held vertical)
    i = slot["elbow"]
    m = d.jog(i, {"v": "forearm level"},
              "\nELBOW (upper arm is vertical): move until the forearm is level "
              "(horizontal, pointing forward), press v.")
    d.goto(i, m["v"] + 50)
    s = d.ask("Elbow moved +5 deg. Did the gripper end go UP or DOWN?  u/d: ", ("u", "d"))
    d.goto(i, m["v"])
    lim = d.jog(i, LH, "Move it slowly each way to just before it comes near the upper arm, "
                "base or table, mark [ and ].")
    d.goto(i, m["v"])
    cal["elbow"] = {"level": m["v"], "up_is_plus": s == "u",
                    "lo": min(lim.values()), "hi": max(lim.values())}

    # 5. gripper
    i = slot["gripper"]
    m = d.jog(i, {"o": "open (wide, not straining)",
                  "c": "closed: the gap a little narrower than your block"},
              "\nGRIPPER: no block in the jaws, ever, during this. Lay the block on the table\n"
              "beside the arm, out of its reach. Set the jaws open, press o. Then close them until\n"
              "the gap looks a little narrower than the block, judged by eye, press c.")
    d.goto(i, (m["o"] + m["c"]) // 2)
    cal["gripper"] = {"open": m["o"], "closed": m["c"]}

    # Everything marked so far is saved now, before anybody reaches in to measure.
    b.send("H")
    out = a.out
    with open(out, "w") as f:
        json.dump(cal, f, indent=2)
    print("\nheld. The marked angles are saved in %s." % out)
    print("The three lengths need a ruler, so the arm must not be powered. Do this in order:")
    print("  1. Open the stop switch.")
    print("  2. Push a support under the forearm from the side, for example a box. No finger")
    print("     between the two: the arm comes down on it when the power goes. Do not catch it.")
    print("  3. Pull the plug of the 5 V servo adapter.")
    while input("Type MEASURE when all three are done: ").strip() != "MEASURE":
        pass
    print("Now measure with a ruler (mm, centre of each servo shaft):")
    for key, what in (("base_h", "table to shoulder shaft"),
                      ("l1", "shoulder shaft to elbow shaft"),
                      ("l2", "elbow shaft to the point between the gripper jaws")):
        while True:
            try:
                cal[key] = float(input("  %s: " % what))
                break
            except ValueError:
                pass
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
        a.amp = max(1, min(a.amp, 15))
    rc = {"ports": cmd_ports, "park": cmd_park, "monitor": cmd_monitor, "jog": cmd_jog, "wave": cmd_wave,
          "resume": cmd_resume, "calib": cmd_calib, "selftest": cmd_selftest}[a.cmd](a)
    sys.exit(rc or 0)


if __name__ == "__main__":
    main()
