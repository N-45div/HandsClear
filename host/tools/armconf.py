#!/usr/bin/env python3
"""armconf.py - turn the result of "armlink.py calib" into the arm lines of arm.conf.

    python armconf.py arm_calib.json

Prints SB_LINKS, INVERT, Q90, GRIP and SB_LIMITS. Copy them into arm.conf by hand,
then add POINTS, PICK, CARRY and SPEED yourself (docs/first-run.md).
The servo angle is 90 + sign * (joint angle - Q90); sign is -1 where INVERT has the joint's bit.
"""
import json
import sys


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    cal = json.load(open(sys.argv[1]))
    # devarm drives servo 1 to 4 as base, shoulder, elbow, gripper: GPIO42, 41, 47, 21.
    want = {"base": 42, "shoulder": 41, "elbow": 47, "gripper": 21}
    if cal.get("pins_by_joint") != want:
        sys.exit("The calibration was made with other servo pins (%s).\nThe software needs %s.\n"
                 "Swap the plugs and calibrate again." % (cal.get("pins_by_joint"), want))
    # joint angle at the pose that was marked (base ahead, upper arm up, forearm level)
    joints = [("base", "fwd", "left_is_plus", 0), ("shoulder", "vert", "back_is_plus", 90),
              ("elbow", "level", "up_is_plus", -90)]
    sign, q90, limits, invert = [], [], [], 0
    for i, (name, mark, plus, joint_at_mark) in enumerate(joints):
        c = cal[name]
        s = 1 if c[plus] else -1
        o = joint_at_mark - s * (c[mark] / 10 - 90)
        a, b = (o + s * (c[k] / 10 - 90) for k in ("lo", "hi"))
        sign.append(s)
        q90.append(o)
        limits += [min(a, b), max(a, b)]
        invert |= 0 if s > 0 else 1 << i
    f = lambda v: ",".join("%.1f" % x for x in v)
    print("SB_LINKS=%s" % f([cal["base_h"], cal["l1"], cal["l2"]]))
    print("INVERT=%d" % invert)
    print("Q90=%s" % f(q90))
    print("GRIP=%s" % f([cal["gripper"]["open"] / 10, cal["gripper"]["closed"] / 10]))
    print("SB_LIMITS=%s" % f(limits))


if __name__ == "__main__":
    main()
