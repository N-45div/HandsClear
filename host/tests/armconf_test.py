#!/usr/bin/env python3
"""Hardware-free test of armconf.py and of the sample arm.conf: python host/tests/armconf_test.py"""
import contextlib
import io
import json
import re
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "host" / "tools"))
import armconf
import armlink


def check(ok, message):
    if not ok:
        raise AssertionError(message)
    print("ok    " + message)


def conf(path):
    values = {}
    for line in open(path):
        m = re.match(r"([A-Z_0-9]+)=([0-9.,-]+)", line)
        if m:
            values[m.group(1)] = [float(v) for v in m.group(2).split(",")]
    return values


def proto_limits():
    text = (ROOT / "firmware/surgbot_arm/sbproto.h").read_text()
    pick = lambda n: [int(v) / 10 for v in re.search(n + r"\[SBP_NSERVO\] = \{([^}]*)\}", text).group(1).split(",")]
    return pick("LIM_LO"), pick("LIM_HI")


def test_sample():
    c = conf(ROOT / "qnx/scripts/arm.conf")
    invert, q90, lim = int(c["INVERT"][0]), c["Q90"], c["SB_LIMITS"]
    lo, hi = proto_limits()
    for i, name in enumerate(armconf.NAMES):
        sign = -1 if invert >> i & 1 else 1
        servo = sorted(90 + sign * (lim[2 * i + k] - q90[i]) for k in (0, 1))
        home = armconf.HOME[i]
        check(servo[0] >= max(home - armlink.CAL_LO[i] / 10, lo[i]) and servo[1] <= min(home + armlink.CAL_HI[i] / 10, hi[i]),
              "sample arm.conf: the %s limits (servo %.0f to %.0f) are ones calib can produce" %
              (name, servo[0], servo[1]))
    m, why = armconf.cycle_margin(c["SB_LINKS"], lim, q90, invert,
                                  ((c["POINTS"][0], c["POINTS"][1]), (c["POINTS"][2], c["POINTS"][3])),
                                  c["PICK"][0], c["CARRY"][0])
    check(m is not None, "sample arm.conf: the points, PICK and CARRY are reachable (%s)" % why)


def calib(shoulder=(100, 950), links=(55, 110, 120)):
    return {"pins_by_joint": {"base": 42, "shoulder": 41, "elbow": 47, "gripper": 21},
            "base": {"fwd": 900, "left_is_plus": True, "lo": 400, "hi": 1400},
            "shoulder": {"vert": 450, "back_is_plus": False, "lo": shoulder[0], "hi": shoulder[1]},
            "elbow": {"level": 1420, "up_is_plus": True, "lo": 1020, "hi": 1780},
            "gripper": {"open": 700, "closed": 1050},
            "base_h": links[0], "l1": links[1], "l2": links[2]}


def run(cal, *args):
    with tempfile.TemporaryDirectory() as d:
        path = Path(d) / "cal.json"
        path.write_text(json.dumps(cal))
        out = io.StringIO()
        with contextlib.redirect_stdout(out), patch_argv([str(path), *args]):
            rc = armconf.main()
    return rc, out.getvalue()


@contextlib.contextmanager
def patch_argv(args):
    old = sys.argv
    sys.argv = ["armconf.py"] + args
    try:
        yield
    finally:
        sys.argv = old


def test_suggestion():
    rc, out = run(calib())
    check(rc == 0 and "POINTS=" in out and "PICK=" in out and "CARRY=" in out, "armconf prints a suggestion")
    check("PICK must be the height" in out, "and says that PICK must be the block's grip height")
    pts = [float(v) for v in re.search(r"POINTS=(\S+)", out).group(1).split(",")]
    check(pts[0] == pts[2] and pts[1] == -pts[3], "the places are left/right symmetric")
    lim = [float(v) for v in re.search(r"SB_LIMITS=(\S+)", out).group(1).split(",")]
    m, why = armconf.cycle_margin((55, 110, 120), lim, (0, 45, -142), 2, ((pts[0], pts[1]), (pts[2], pts[3])),
                                  float(re.search(r"PICK=(\S+)", out).group(1)), float(re.search(r"CARRY=(\S+)", out).group(1)))
    check(m is not None, "the suggestion passes the path check")
    rc, out = run(calib(), "--pick", "35")
    check("PICK=35" in out, "--pick fits the suggestion to the block's height")


def test_none():
    rc, out = run(calib(shoulder=(450, 700)))
    check(rc == 1 and "No POINTS" in out and "shoulder lower limit" in out,
          "no fit: it says which limit is in the way")
    cal = calib()
    del cal["l2"]
    try:
        run(cal)
        check(False, "missing lengths are refused")
    except SystemExit as e:
        check("lengths" in str(e), "a file without the lengths says so")


def test_grip():
    rc, out = run(calib())
    check(rc == 0 and "GRIP=70.0,105.0" in out, "jaws parked at 90 inside 70 to 105: the GRIP line is printed")
    for lo, hi in ((890, 1050), (700, 910), (900, 1100), (1050, 900)):
        cal = calib()
        cal["gripper"] = {"open": lo, "closed": hi}
        rc, out = run(cal)
        check(rc == 1 and "GRIP=" not in out and "No GRIP line" in out and "narrower block" in out and
              "horn" in out, "marked %d to %d: parked jaws not inside with 2 degrees to spare: no GRIP line, and what to do" %
              (lo // 10, hi // 10))
    cal = calib()
    cal["gripper"] = {"open": 880, "closed": 1100}
    check(run(cal)[0] == 0, "2 degrees to spare is enough")


if __name__ == "__main__":
    test_grip()
    test_sample()
    test_suggestion()
    test_none()
    print("armconf test passed")
