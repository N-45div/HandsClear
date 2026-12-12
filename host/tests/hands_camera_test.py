#!/usr/bin/env python3
"""The camera reader of host/vision/hands.py against a made-up camera: a picture that
comes out of the driver's buffer (a read that returns at once) must be thrown away,
and a picture that had to be waited for must be kept. Needs opencv (pip install
opencv-contrib-python); without it this says so and stops."""
import os
import sys
import time

try:
    import numpy as np
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "vision"))
    import hands
except ImportError as e:
    print("skipped:", e)
    sys.exit(0)

PERIOD = 0.05


class FakeCap:
    """read() takes the time of the script's next entry, then returns a picture marked with its number."""

    def __init__(self, delays):
        self.delays, self.n = list(delays), 0

    def isOpened(self):
        return True

    def get(self, prop):
        return 1 / PERIOD if prop == hands.cv2.CAP_PROP_FPS else 0

    def read(self):
        if self.n >= len(self.delays):
            return False, None
        time.sleep(self.delays[self.n])
        self.n += 1
        return True, np.full((2, 2, 3), self.n, np.uint8)


bad = 0


def check(text, ok, extra=""):
    global bad
    bad += not ok
    print(("ok    " if ok else "FAIL  ") + text, extra)


# Three reads at once (a buffer being emptied), then pictures at the camera's own pace.
cap = FakeCap([0, 0, 0] + [PERIOD] * 5)
cam = hands.Camera("0", cap)
seen = []
while not cam.ended:
    with cam.cond:
        cam.cond.wait_for(lambda: cam.count > len(seen) or cam.ended, 1)
        if cam.count > len(seen):
            seen.append(int(cam.frame[0, 0, 0]))
check("buffered pictures are dropped", cam.dropped == 3, f"dropped {cam.dropped}")
check("only the waited-for ones count", cam.count == 5 and seen and min(seen) >= 4, f"count {cam.count} seen {seen}")

# A camera that is slow (dark room, long exposure) loses nothing.
cap = FakeCap([PERIOD * 2] * 4)
cam = hands.Camera("0", cap)
time.sleep(0.6)
check("slow pictures are all kept", cam.count == 4 and cam.dropped == 0, f"count {cam.count}")

# The frame handed on is never older than the stamp: `after` needs two newer pictures.
cap = FakeCap([PERIOD] * 6)
cam = hands.Camera("0", cap)
got = cam.after(1)
check("after() waits for a second picture", got is not None and int(got[0, 0, 0]) >= 3, f"frame {None if got is None else int(got[0, 0, 0])}")
print("all ok" if not bad else f"{bad} FAILED")
sys.exit(1 if bad else 0)
