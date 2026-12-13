#!/usr/bin/env python3
"""Hardware-free test of armlink.py: python host/tests/armlink_test.py

No COM port is opened. The board and the keyboard are replaced by fakes.
"""
import contextlib
import io
import json
import math
import os
import re
import sys
import tempfile
import types
from pathlib import Path
from unittest.mock import patch

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import armlink


def check(ok, message):
    if not ok:
        raise AssertionError(message)
    print("ok    " + message)


def status(flags, servo=(900, 450, 1420, 900)):
    return {"seq": 0, "ms": 0, "servo": list(servo), "joy": [0] * 4, "btn": 0,
            "flags": flags, "jseq": 0, "bad": 0}


class FakeBoard:
    """Holds after an H, jogs after an L, and loses the link after `loss` L lines."""
    loss = 5
    sent = []

    def __init__(self, port):
        FakeBoard.sent = self.sent = []
        self.status = status(0x40)
        self.status_at = 0.0
        self.ls = 0

    def fresh(self):
        self.status = None

    def wait_status(self, secs=2.0):
        self.status = status(0x40)
        return self.status

    def send(self, text):
        self.sent.append(text.strip())
        if text.strip() == "H":
            self.status = status(0x20)
        elif text.strip() == "L":
            self.ls += 1
            self.status = status(0x04 if self.ls > self.loss else 0x08)

    def poll(self):
        return self.status


def test_jog():
    out = io.StringIO()
    with patch.object(armlink, "Board", FakeBoard), patch("time.sleep"), contextlib.redirect_stdout(out):
        rc = armlink.cmd_jog(types.SimpleNamespace(port="x"))
    sent = FakeBoard.sent
    check(sent[0] == "H" and sent.count("H") == 1, "jog sends one H first, before any L")
    check(sent[1:] == ["L"] * 6 and rc == 1, "jog stops at the first report of the lost link, with no more L")
    check("link was lost" in out.getvalue() and "does not start again by itself" in out.getvalue(),
          "jog says in a sentence that it is over for good")


def test_getkey_windows():
    fake = types.ModuleType("msvcrt")
    fake.kbhit = lambda: True
    fake.getwch = lambda: "g"
    with patch.object(sys, "platform", "win32"), patch.dict(sys.modules, {"msvcrt": fake}):
        check(armlink.getkey(0) == "g", "getkey(0) on Windows looks at the keyboard once")
        fake.kbhit = lambda: False
        check(armlink.getkey(0) is None, "getkey(0) on Windows returns None with no key")


class FakeDriver:
    def __init__(self, board):
        self.b = board

    def ask(self, prompt, options=None):
        EVENTS.append("ask:" + prompt[:20])
        if options and "go" in options:
            return "go"
        if prompt.startswith("Which joint"):
            return "bseg"[len([e for e in EVENTS if e.startswith("ask:Which")]) - 1]
        return options[0] if options else ""

    def jog(self, i, marks, help_text):
        return {k: 450 for k in marks} if len(marks) == 1 else \
               {k: v for k, v in zip(marks, (400, 500))}

    def goto(self, i, v10):
        pass

    def wiggle(self, i, amp10=40):
        pass


EVENTS = []


def test_calib_order():
    answers = iter(["x", "MEASURE", "55", "110", "120"])
    with tempfile.TemporaryDirectory() as d:
        out = os.path.join(d, "cal.json")

        def fake_input(prompt=""):
            EVENTS.append("input:" + prompt[:12])
            if prompt.startswith("Type MEASURE"):
                # what is on disk when the lengths are about to be asked
                with open(out) as f:
                    saved = json.load(f)
                EVENTS.append("saved:" + ",".join(sorted(saved)))
            return next(answers)

        board = FakeBoard("x")
        board.status = status(0x20)
        board.wait_status = lambda secs=2.0: board.status
        with patch.object(armlink, "Driver", FakeDriver), patch("builtins.input", fake_input), \
                contextlib.redirect_stdout(io.StringIO()):
            armlink.calibrate(types.SimpleNamespace(port="x", out=out), board)
        with open(out) as f:
            final = json.load(f)
    saved = [e for e in EVENTS if e.startswith("saved:")][0]
    check("gripper" in saved and "base_h" not in saved, "angles are saved before anybody is asked to measure")
    check(EVENTS.index(saved) < max(i for i, e in enumerate(EVENTS) if e.startswith("input:")),
          "and the lengths are asked after the confirmation")
    check(final["base_h"] == 55 and final["l2"] == 120 and "gripper" in final, "the lengths are added at the end")
    check(sum(e.startswith("input:Type MEASURE") for e in EVENTS) == 2,
          "a wrong word at the confirmation asks again")


ROOT = Path(__file__).resolve().parents[2]


def jaw_height(servo_shoulder, servo_elbow, links=(55, 110, 120)):
    """z of the jaws for servo angles (degrees), with the sample arm.conf: Q90 45 and -142,
    the shoulder inverted (INVERT=2)."""
    q1 = math.radians(45 - (servo_shoulder - 90))
    q2 = math.radians(-142 + (servo_elbow - 90))
    return links[0] + links[1] * math.sin(q1) + links[2] * math.sin(q1 + q2)


def corners(lo, hi, home=(450, 1420)):
    """Lowest jaw height over the four corners of the window of the shoulder and the elbow."""
    sh = [(home[0] - lo[0]) / 10, (home[0] + hi[0]) / 10]
    el = [(home[1] - lo[1]) / 10, (home[1] + hi[1]) / 10]
    return min((jaw_height(s, e), s, e) for s in sh for e in el)


def test_windows():
    # The window is around the rest pose of the board, not around where the arm is now.
    text = (ROOT / "firmware/surgbot_arm/surgbot_arm.ino").read_text()
    span = [int(v) for v in re.search(r"JOG_SPAN\[SBP_NSERVO\] = \{([^}]*)\}", text).group(1).split(",")]
    z, s, e = corners((span[1], span[2]), (span[1], span[2]))
    print("      jog window, lowest corner: shoulder servo %.0f, elbow servo %.0f: jaws %.1f mm" % (s, e, z))
    check(z >= 30, "the jaws stay over the table at the worst corner of the jog window")
    z, s, e = corners((armlink.CAL_LO[1], armlink.CAL_LO[2]), (armlink.CAL_HI[1], armlink.CAL_HI[2]))
    print("      calib window, lowest corner: shoulder servo %.0f, elbow servo %.0f: jaws %.1f mm" % (s, e, z))
    check(z >= 10, "the jaws stay over the table at the worst corner of calib's window")
    check(armlink.CAL_HI[1] >= 500, "the shoulder may lean 50 degrees forward")
    with patch.object(armlink, "getkey", lambda t=0: None), patch("time.sleep"):
        board = FakeBoard("x")
        board.status = status(0x20, servo=(900, 450, 1420, 900))
        d = armlink.Driver(board)
        check(d.hi[1] == 450 + 500 and d.lo[1] == 0, "from the rest pose the window is around the rest pose")
        # A second run starts where the first one ended, 40 degrees forward: the window stays put.
        board.status = status(0x20, servo=(900, 850, 1420, 900))
        d = armlink.Driver(board)
        check(d.hi[1] == 950 and d.t[1] == 850, "a run that starts away from the rest pose does not move the window")
        # Outside the window already: it may only go back, not further.
        board.status = status(0x20, servo=(900, 1000, 1000, 900))
        d = armlink.Driver(board)
        check(d.hi[1] == 1000 and d.lo[1] == 0, "outside the window on top: no further out, back is free")
        check(d.lo[2] == 1000 and d.hi[2] == 1800, "outside the window below: the same")
        d.goal[1] = max(d.lo[1], min(d.hi[1], 1100))
        check(d.goal[1] == 1000, "so a goal further out is cut at where the arm stands")


if __name__ == "__main__":
    test_jog()
    test_getkey_windows()
    test_calib_order()
    test_windows()
    print("armlink test passed")
