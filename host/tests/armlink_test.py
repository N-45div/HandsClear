#!/usr/bin/env python3
"""Hardware-free test of armlink.py: python host/tests/armlink_test.py

No COM port is opened. The board and the keyboard are replaced by fakes.
"""
import contextlib
import io
import json
import math
import os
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


def test_shoulder_span():
    # From the rest pose (upper arm up, forearm level) the shoulder may lean 50 degrees forward.
    # The jaws are then at base_h + l1 sin 40 - l2 sin 50 over the table, with the sample lengths.
    check(armlink.CAL_SPAN[1] == 500, "shoulder span is 50 degrees")
    base_h, l1, l2 = 55, 110, 120
    z = base_h + l1 * math.sin(math.radians(40)) + l2 * math.sin(math.radians(40 - 90))
    check(z > 30, "with the sample lengths the jaws stay %.0f mm over the table at 50 degrees" % z)


if __name__ == "__main__":
    test_jog()
    test_getkey_windows()
    test_calib_order()
    test_shoulder_span()
    print("armlink test passed")
