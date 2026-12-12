#!/usr/bin/env python3
"""Camera AI for the robot cell: is there a hand in the picture?

    python host/vision/hands.py                    the first camera
    python host/vision/hands.py --source 1         another camera
    python host/vision/hands.py --source clip.mp4  a recording (for tests)
    python host/vision/hands.py --markers m.png    write the two markers to print

Needs: pip install opencv-contrib-python. The model is Google's MediaPipe palm
detector in the ONNX form published by OpenCV Zoo (host/vision/MODEL.md).

It sends "clear", "hand" or "blind" to the QNX target through the cell screen's
server. Whatever it says can only hold the arm: "clear" takes away its own veto
and nothing else. "blind" is sent when
  - one of the two printed markers in the cell is not in view (covered,
    turned away, too dark, out of focus)
  - the picture has stopped changing
and if this program stops, QNX treats the silence as a veto too.

Each report carries the target's own clock, read BEFORE the picture was taken,
so QNX can tell how old the picture is and drop it if it is too old.

Limits, stated plainly: this is an off-the-shelf hand model on a laptop. It can
miss a hand, above all in a glove or behind something, and a camera driver that
hands out old pictures at normal speed is not noticed. That is why it is never
the thing that lets the arm start.
"""
import argparse
import http.client
import os
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor

import cv2
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
MODEL = os.path.join(HERE, "palm_detection_mediapipe_2023feb.onnx")
SIDE = 192                       # the model looks at 192 x 192 pixels
MARKERS = (0, 1)                 # DICT_4X4_50, at two far corners of the cell
FROZEN_AFTER = 4                 # identical pictures in a row
BUFFERED = 0.3                   # a read faster than this part of a picture interval came from a buffer
DICT = cv2.aruco.getPredefinedDictionary(cv2.aruco.DICT_4X4_50)
COLORS = {"clear": (74, 119, 20), "hand": (31, 32, 200), "blind": (5, 150, 220)}


# OpenCV takes every core by default and then waits for the slowest one, which on
# a busy laptop made a round late enough to count as silence.
cv2.setNumThreads(4)


class Camera:
    """Keeps only the newest picture, and counts them. A picture that came out of
    the driver's buffer is thrown away: the stamp that goes with a picture is
    taken before it, and a buffered one is older than that."""

    def __init__(self, source, cap=None):
        self.live = cap is not None or source.isdigit()
        if cap is not None:             # a test brings its own camera
            self.cap = cap
        elif self.live:
            self.cap = cv2.VideoCapture(int(source), cv2.CAP_DSHOW if os.name == "nt" else cv2.CAP_ANY)
            self.cap.set(cv2.CAP_PROP_FRAME_WIDTH, 1280)
            self.cap.set(cv2.CAP_PROP_FRAME_HEIGHT, 720)
            self.cap.set(cv2.CAP_PROP_BUFFERSIZE, 1)
        else:
            self.cap = cv2.VideoCapture(source)
        if not self.cap.isOpened():
            sys.exit(f"cannot open {source}")
        self.cond = threading.Condition()
        self.count, self.frame, self.ended, self.dropped = 0, None, False, 0
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        period = 1 / (self.cap.get(cv2.CAP_PROP_FPS) or 30)
        while True:
            began = time.monotonic()
            ok, frame = self.cap.read()
            # A read that returns at once, far sooner than the camera makes a
            # picture, did not wait for one: it was already in a buffer.
            if ok and self.live and time.monotonic() - began < BUFFERED * period:
                self.dropped += 1
                continue
            with self.cond:
                if ok:
                    self.frame, self.count = frame, self.count + 1
                else:
                    self.ended = True
                self.cond.notify_all()
            if not ok:
                return
            if not self.live:
                time.sleep(period)

    def after(self, count, timeout=1.0):
        """The second picture that arrives after number `count`: the first one
        may have been on its way already."""
        with self.cond:
            self.cond.wait_for(lambda: self.count >= count + 2 or self.ended, timeout)
            return self.frame if self.count >= count + 2 else None


class Palms:
    """The palm detector, run on two overlapping squares, so that a hand far from
    the camera is not too small to find, and on the whole picture, so that a
    near one is not cut in two where the squares meet."""

    def __init__(self, threshold, pool):
        self.nets = [cv2.dnn.readNet(MODEL) for _ in range(3)]      # one per square, they run together
        self.pool = pool
        self.threshold = threshold
        grid = []
        for cells, per_cell in ((24, 2), (12, 6)):       # the model's fixed anchors
            for y in range(cells):
                for x in range(cells):
                    grid += [((x + 0.5) / cells, (y + 0.5) / cells)] * per_cell
        self.anchors = np.array(grid, np.float32)

    def _square(self, net, part, dx, dy):
        h, w = part.shape[:2]
        side = max(h, w)
        top, left = (side - h) // 2, (side - w) // 2
        full = cv2.copyMakeBorder(part, top, side - h - top, left, side - w - left, cv2.BORDER_CONSTANT)
        rgb = cv2.cvtColor(cv2.resize(full, (SIDE, SIDE), interpolation=cv2.INTER_AREA), cv2.COLOR_BGR2RGB)
        net.setInput((rgb.astype(np.float32) / 255)[None])
        out = net.forward(net.getUnconnectedOutLayersNames())
        boxes, scores = (out[0], out[1]) if out[0].shape[-1] == 18 else (out[1], out[0])
        score = 1 / (1 + np.exp(-np.clip(scores.reshape(-1), -50, 50)))
        boxes = boxes.reshape(-1, 18)
        found = []
        for i in np.flatnonzero(score >= self.threshold):
            at = self.anchors[i]
            points = (boxes[i, 4:].reshape(7, 2) / SIDE + at) * side - (left, top) + (dx, dy)
            center = (boxes[i, :2] / SIDE + at) * side - (left, top) + (dx, dy)
            size = boxes[i, 2:4] / SIDE * side
            found.append((float(score[i]), center - size / 2, size, points))
        return found

    def find(self, frame):
        h, w = frame.shape[:2]
        squares = [(frame, 0, 0)]
        if h < w <= 2 * h:
            squares += [(frame[:, x:x + h], x, 0) for x in (0, w - h)]
        jobs = [self.pool.submit(self._square, net, *sq) for net, sq in zip(self.nets, squares)]
        found = [f for job in jobs for f in job.result()]
        if not found:
            return []
        boxes = [[float(v) for v in (*f[1], *f[2])] for f in found]
        keep = cv2.dnn.NMSBoxes(boxes, [f[0] for f in found], self.threshold, 0.3)
        return [found[int(i)] for i in np.array(keep).flatten()]


class Judge:
    """One picture in, one word out."""

    def __init__(self, confidence):
        self.pool = ThreadPoolExecutor(4)
        self.palms = Palms(confidence, self.pool)
        self.markers = cv2.aruco.ArucoDetector(DICT)
        self.before, self.same = None, 1

    def _find_markers(self, frame):
        half = cv2.resize(cv2.cvtColor(frame, cv2.COLOR_BGR2GRAY), None, fx=0.5, fy=0.5, interpolation=cv2.INTER_AREA)
        corners, ids, _ = self.markers.detectMarkers(half)
        return [c * 2 for c in corners], set() if ids is None else {int(i) for i in ids.flatten()}

    def look(self, frame):
        """Returns (word, why, hands, marker corners)."""
        small = cv2.resize(frame, (160, 90), interpolation=cv2.INTER_AREA)
        self.same = self.same + 1 if self.before is not None and np.array_equal(small, self.before) else 1
        self.before = small

        looking = self.pool.submit(self._find_markers, frame)
        hands = self.palms.find(frame)
        corners, seen = looking.result()

        # A hand is reported even when a marker is hidden: it says more.
        if hands:
            return "hand", "hand in the cell", hands, corners
        if self.same >= FROZEN_AFTER:
            return "blind", "the picture is frozen", hands, corners
        missing = [m for m in MARKERS if m not in seen]
        if missing:
            return "blind", f"marker {missing[0]} is not in view", hands, corners
        return "clear", "no hand", hands, corners


def draw(frame, word, hands, corners):
    h, w = frame.shape[:2]
    color = COLORS[word]
    for c in corners:
        cv2.polylines(frame, [c.astype(int)], True, (74, 119, 20), 3)
    for score, corner, size, points in hands:
        a, b = corner - size * 0.4, corner + size * 1.4
        cv2.rectangle(frame, tuple(int(v) for v in a), tuple(int(v) for v in b), color, 5)
        for x, y in points:
            cv2.circle(frame, (int(x), int(y)), 7, (255, 255, 255), -1)
            cv2.circle(frame, (int(x), int(y)), 7, color, 3)
    cv2.rectangle(frame, (0, 0), (w - 1, h - 1), color, 12)
    return frame


class Preview:
    """Sends the marked-up picture to the cell screen, newest only, from its own
    thread: a slow screen must not delay a report."""

    def __init__(self, server):
        self.server, self.cond, self.todo = server, threading.Condition(), None
        threading.Thread(target=self._run, daemon=True).start()

    def show(self, *what):
        with self.cond:
            self.todo = what
            self.cond.notify()

    def _run(self):
        while True:
            with self.cond:
                self.cond.wait_for(lambda: self.todo)
                (frame, word, hands, corners), self.todo = self.todo, None
            picture = cv2.resize(draw(frame.copy(), word, hands, corners), (960, 540))
            request(self.server, "POST", "/frame",
                    cv2.imencode(".jpg", picture, [cv2.IMWRITE_JPEG_QUALITY, 80])[1].tobytes())


def request(server, method, path, body=None):
    conn = http.client.HTTPConnection(server, timeout=0.5)
    try:
        conn.request(method, path, body)
        reply = conn.getresponse()
        data = reply.read()
        return data if reply.status == 200 else None
    except OSError:
        return None
    finally:
        conn.close()


class Watch:
    """Looks at the cell, round after round, and reports what it saw."""

    def __init__(self, a):
        self.a, self.judge = a, Judge(a.confidence)     # the models load before the camera opens
        self.cam = Camera(a.source)
        self.preview = None if a.no_send else Preview(a.server)
        self.said = self.contact = self.sent = None
        self.gap, self.reports = 0, 0

    def run(self):
        while not self.cam.ended:
            stamp = b"0" if self.preview is None else request(self.a.server, "GET", "/now")   # before the picture
            frame = self.cam.after(self.cam.count)
            if frame is None:
                continue            # no picture: QNX hears nothing, and that is a veto
            word, why, hands, corners = self.judge.look(frame)
            ok = True
            if self.preview:
                ok = stamp is not None and request(
                    self.a.server, "POST", "/camera", f"{word} {int(stamp)}") is not None
                self.preview.show(frame, word, hands, corners)
            self._note(word, why, ok)
        print(f"{self.reports} reports, longest time between two: {1000 * self.gap:.0f} ms")

    def _note(self, word, why, ok):
        now = time.monotonic()
        if ok:
            self.reports += 1
            if self.sent:
                self.gap = max(self.gap, now - self.sent)
            self.sent = now
        if (word, why) != self.said:
            print(time.strftime("%H:%M:%S"), word, "-", why, flush=True)
            self.said = (word, why)
        if ok != self.contact and self.preview:
            print(time.strftime("%H:%M:%S"), "talking to the cell" if ok else "cannot reach the cell", flush=True)
            self.contact = ok


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--source", default="0", help="camera number or a video file")
    ap.add_argument("--server", default="127.0.0.1:8080")
    ap.add_argument("--confidence", type=float, default=0.5, help="lower = more vetoes")
    ap.add_argument("--markers", metavar="FILE", help="write the markers to print, and stop")
    ap.add_argument("--no-send", action="store_true", help="only print what it would say")
    a = ap.parse_args()

    if a.markers:
        tiles = [cv2.copyMakeBorder(cv2.aruco.generateImageMarker(DICT, m, 600), 100, 100, 100, 100,
                                    cv2.BORDER_CONSTANT, value=255) for m in MARKERS]
        cv2.imwrite(a.markers, np.hstack(tiles))
        print(f"{a.markers}: cut them apart, keep the white border, put them at two far corners of the cell")
        return
    Watch(a).run()


if __name__ == "__main__":
    main()
