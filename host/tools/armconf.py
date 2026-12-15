#!/usr/bin/env python3
"""armconf.py - turn the result of "armlink.py calib" into the arm lines of arm.conf.

    python armconf.py arm_calib.json [--pick MM]

Prints SB_LINKS, INVERT, Q90, GRIP and SB_LIMITS. Copy them into arm.conf by hand.
Then it prints a suggestion for POINTS, PICK and CARRY that fits these links and limits.
PICK is only a height that fits: measure the height of the middle between the jaws when
they hold YOUR block, and give it as --pick to get a suggestion that fits that height.
Add SPEED yourself (docs/first-run.md).
The servo angle is 90 + sign * (joint angle - Q90); sign is -1 where INVERT has the joint's bit.
"""
import argparse
import json
import math
import sys

HOME = (90.0, 45.0, 142.0)     # servo angles of the rest pose after a park (sbproto.h)
Z_MIN = 5.0                    # the jaws never go lower than this (kin.c)
NAMES = ("base", "shoulder", "elbow")


def ik(links, limits, p):
    """Mirror of sb_ik in qnx/common/kin.c. Returns (joint angles in degrees, None), or
    (None, what is in the way) when the arm cannot be there."""
    base_h, l1, l2 = links
    x, y, z = p
    if z < Z_MIN:
        return None, "the table (the jaws would be below %.0f mm)" % Z_MIN
    wr, wz = math.hypot(x, y), z - base_h
    q0 = math.atan2(y, x)
    d = (wr * wr + wz * wz - l1 * l1 - l2 * l2) / (2 * l1 * l2)
    if abs(d) > 1:
        return None, "the reach (the point is too far from the base or too close to it)"
    q2 = -math.acos(d)
    q1 = math.atan2(wz, wr) - math.atan2(l2 * math.sin(q2), l1 + l2 * math.cos(q2))
    q = [math.degrees(v) for v in (q0, q1, q2)]
    for i in (2, 1, 0):
        if q[i] < limits[2 * i] + 0.2:
            return None, "the %s lower limit" % NAMES[i]
        if q[i] > limits[2 * i + 1] - 0.2:
            return None, "the %s upper limit" % NAMES[i]
    return q, None


def segment(links, limits, a, b):
    """The straight path from a to b, as sb_ik is asked for it. Returns the smallest distance
    to a joint limit (degrees), or None and what is in the way."""
    margin = 1e9
    for k in range(33):
        p = [a[j] + (b[j] - a[j]) * k / 32 for j in range(3)]
        q, why = ik(links, limits, p)
        if q is None:
            return None, why
        margin = min([margin] + [min(q[i] - limits[2 * i], limits[2 * i + 1] - q[i]) for i in range(3)])
    return margin, None


def fk(links, q):
    """Mirror of sb_fk: the tip (mm) for the joint angles q (degrees)."""
    base_h, l1, l2 = links
    a1, a2 = math.radians(q[1]), math.radians(q[1] + q[2])
    r = l1 * math.cos(a1) + l2 * math.cos(a2)
    return (r * math.cos(math.radians(q[0])), r * math.sin(math.radians(q[0])),
            base_h + l1 * math.sin(a1) + l2 * math.sin(a2))


def rest_tip(links, q90, invert):
    q = [q90[i] + (-1 if invert >> i & 1 else 1) * (HOME[i] - 90) for i in range(3)]
    return fk(links, q), q


def cycle_margin(links, limits, q90, invert, places, low, high):
    """The checks of armctl -C: the cycle path and the first way from the rest pose (qnx/armctl).
    Returns (the smallest distance to a limit in degrees, None) or (None, what is in the way)."""
    (x1, y1), (x2, y2) = places
    path = [(x1, y1, low), (x1, y1, high), (x2, y2, high), (x2, y2, low)]
    legs = [(path[i], path[i + 1]) for i in range(3)]
    r, q = rest_tip(links, q90, invert)
    for i in range(3):
        if q[i] < limits[2 * i] - 1e-4 or q[i] > limits[2 * i + 1] + 1e-4:
            return None, "the %s limit at the rest pose" % NAMES[i]
    zl = max(r[2], high)
    up = (r[0], r[1], zl)
    legs.append((r, up))
    for px, py in places:
        legs += [(up, (px, py, zl)), ((px, py, zl), (px, py, high))]
    margin = 1e9
    for a, b in legs:
        m, why = segment(links, limits, a, b)
        if m is None:
            return None, why
        margin = min(margin, m)
    return margin, None


def suggest(links, limits, q90, invert, pick=None):
    """A small search: two places left and right of the arm's axis, the same distance forward."""
    best, blocked = None, {}
    for x in range(70, 231, 10):
        for h in range(40, 101, 20):
            for low in ([pick] if pick else range(20, 51, 10)):
                for high in (low + d for d in (30, 50, 70, 90)):
                    m, why = cycle_margin(links, limits, q90, invert, ((x, -h), (x, h)), low, high)
                    if m is None:
                        blocked[why] = blocked.get(why, 0) + 1
                    elif best is None or m > best[0]:
                        best = (m, x, h, low, high)
    return best, blocked


REST_GRIP = 90      # the servo angle of the jaws at the rest pose (sbproto.h HOME)
REST_SPARE = 2     # degrees the rest angle must stay inside the marked range

CONF_COUNTS = {
    "SB_LINKS": 3,
    "INVERT": 1,
    "Q90": 3,
    "GRIP": 2,
    "SB_LIMITS": 6,
    "POINTS": 4,
    "PICK": 1,
    "CARRY": 1,
    "SPEED": 1,
}


def parse_arm_conf(path):
    """Non-executing parser for arm.conf. Rejects shell syntax or bad numbers."""
    out = {}
    with open(path, "r", encoding="utf-8") as f:
        for lineno, raw in enumerate(f, 1):
            line = raw.split("#", 1)[0].strip()
            if not line:
                continue
            if "=" not in line:
                raise ValueError(f"{path}:{lineno}: expected KEY=VALUE")
            key, val = line.split("=", 1)
            key, val = key.strip(), val.strip()
            if key not in CONF_COUNTS:
                raise ValueError(f"{path}:{lineno}: unsupported key {key!r}")
            if key in out:
                raise ValueError(f"{path}:{lineno}: duplicate key {key!r}")
            parts = val.split(",")
            if len(parts) != CONF_COUNTS[key]:
                raise ValueError(
                    f"{path}:{lineno}: {key} expects {CONF_COUNTS[key]} numbers, got {len(parts)}"
                )
            nums = []
            for p in parts:
                try:
                    v = float(p)
                except ValueError as exc:
                    raise ValueError(f"{path}:{lineno}: non-numeric value {p!r} in {key}") from exc
                if not math.isfinite(v):
                    raise ValueError(f"{path}:{lineno}: non-finite value in {key}")
                nums.append(v)
            if key == "INVERT":
                iv = int(nums[0])
                if iv != nums[0] or not (0 <= iv <= 7):
                    raise ValueError(f"{path}:{lineno}: INVERT must be an integer 0..7")
                out[key] = iv
            elif CONF_COUNTS[key] == 1:
                out[key] = nums[0]
            else:
                out[key] = nums
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("calib")
    ap.add_argument("--pick", type=float, help="height of the jaw centre above the table when it holds your block")
    a = ap.parse_args()
    cal = json.load(open(a.calib))
    # devarm drives servo 1 to 4 as base, shoulder, elbow, gripper: GPIO42, 41, 47, 21.
    want = {"base": 42, "shoulder": 41, "elbow": 47, "gripper": 21}
    if cal.get("pins_by_joint") != want:
        sys.exit("The calibration was made with other servo pins (%s).\nThe software needs %s.\n"
                 "Swap the plugs and calibrate again." % (cal.get("pins_by_joint"), want))
    if not all(k in cal for k in ("base_h", "l1", "l2")):
        sys.exit("The file has the marked angles but not the three lengths yet.\n"
                 "Measure them with the arm unpowered and enter them (run calib again, or add\n"
                 "base_h, l1 and l2 in mm to the file).")
    # joint angle at the pose that was marked (base ahead, upper arm up, forearm level)
    joints = [("base", "fwd", "left_is_plus", 0), ("shoulder", "vert", "back_is_plus", 90),
              ("elbow", "level", "up_is_plus", -90)]
    sign, q90, limits, invert = [], [], [], 0
    for i, (name, mark, plus, joint_at_mark) in enumerate(joints):
        c = cal[name]
        s = 1 if c[plus] else -1
        o = joint_at_mark - s * (c[mark] / 10 - 90)
        a_, b_ = (o + s * (c[k] / 10 - 90) for k in ("lo", "hi"))
        sign.append(s)
        q90.append(o)
        limits += [min(a_, b_), max(a_, b_)]
        invert |= 0 if s > 0 else 1 << i
    f = lambda v: ",".join("%.1f" % x for x in v)
    links = [cal["base_h"], cal["l1"], cal["l2"]]
    print("SB_LINKS=%s" % f(links))
    print("INVERT=%d" % invert)
    print("Q90=%s" % f(q90))
    grip = [cal["gripper"]["open"] / 10, cal["gripper"]["closed"] / 10]
    grip_ok = min(grip) + REST_SPARE <= REST_GRIP <= max(grip) - REST_SPARE
    if grip_ok:
        print("GRIP=%s" % f(grip))
    else:
        print("No GRIP line: the jaws are parked at %d degrees (half open), and that is not inside your" % REST_GRIP)
        print("marked %.0f to %.0f with %d degrees to spare. The board would drive the jaws out of their" %
              (min(grip), max(grip), REST_SPARE))
        print("range at every park. Use a narrower block so that the gap of the closed jaws is wider,")
        print("or fit the gripper horn again with the jaws half open at rest, then run calib again.")
    print("SB_LIMITS=%s" % f(limits))
    rc = 0 if grip_ok else 1

    best, blocked = suggest(links, limits, q90, invert, a.pick)
    print()
    if best is None:
        why = max(blocked, key=blocked.get) if blocked else "nothing"
        print("No POINTS, PICK and CARRY fit these links and limits%s." %
              (" at PICK=%g" % a.pick if a.pick else ""))
        print("Most often in the way: %s." % why)
        print("Mark that limit wider in calib if the arm can really go there, or check the lengths.")
        return 1
    _, x, h, low, high = best
    print("Suggestion, it fits these links and limits (checked as armctl checks it):")
    print("POINTS=%d,%d,%d,%d" % (x, -h, x, h))
    print("PICK=%g" % low)
    print("CARRY=%d" % high)
    print("PICK must be the height of the middle between the jaws when they hold YOUR block, above")
    print("the table. Measure it, then run this again with --pick MM. Measure the two places on the")
    print("table too: POINTS is only where the arm can reach, not where your blocks are.")
    return rc


if __name__ == "__main__":
    sys.exit(main())
